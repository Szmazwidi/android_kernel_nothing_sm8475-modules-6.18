#include "sde_connector.h"
#include "dsi_display.h"
#include "dsi_panel.h"

#include <linux/list.h>
#include <linux/of.h>
#include <linux/err.h>
#include <linux/string.h>

const char *cmd_set_sfm_map[DSI_CMD_SFM_MAX] = {
	"set-frame-command",
	"disable-skip-frame-command",
	"get-reg2f-value-command",
	"get-reg6d-value-command",
	"switch-te-not-follow-source-command",
	"switch-te-follow-source-command",
	"switch-30hz-dimming-command",
	"switch-10hz-dimming-command",
	"switch-1hz-dimming-command",
	"switch-60hz-no-dimming-command",
	"switch-30hz-no-dimming-command",
	"switch-24hz-no-dimming-command",
	"switch-10hz-no-dimming-command",
	"switch-1hz-no-dimming-command",
};

/* The sysfs owner is kept alive until its active callbacks have drained. */
static struct dsi_panel *nt_sfm_panel(struct sde_connector *conn)
{
    struct dsi_display *display;

    if (!conn || conn->connector_type != DRM_MODE_CONNECTOR_DSI ||
        conn->ops.cmd_transfer != dsi_display_cmd_transfer)
        return NULL;
    display = conn->display;
    if (!display || !nt_is_panel_detected(display->panel))
        return NULL;
    return display->panel;
}

int nt_display_alloc_sfm_cmd_packets(struct dsi_display_refresh_rate_cmd_set *cmd,
					u32 packet_count);

int nt_display_alloc_sfm_cmd_packets(struct dsi_display_refresh_rate_cmd_set *cmd,
                                     u32 packet_count)
{
    if (!cmd || !packet_count || cmd->cmds)
        return -EINVAL;

    /* count remains the wire text length; storage includes its NUL. */
    cmd->cmds = kcalloc((size_t)packet_count + 1, sizeof(*cmd->cmds), GFP_KERNEL);
    if (!cmd->cmds)
        return -ENOMEM;

    cmd->count = packet_count;
    return 0;
}

int nt_display_parse_switch_cmds(struct dsi_panel *panel)
{
    struct dsi_parser_utils *nt_utils;
    int i, j, rc;
    ssize_t copied;

    if (!panel)
        return -EINVAL;
    nt_utils = &panel->utils;
    if (!nt_utils->read_string)
        return -EINVAL;

    /* Do not discard previously allocated panel command buffers on reparse. */
    for (i = DSI_CMD_SET_FRAME; i < DSI_CMD_SFM_MAX; i++) {
        if (panel->nt_cmd_sets[i].cmds)
            return -EALREADY;
    }

    for (i = DSI_CMD_SET_FRAME; i < DSI_CMD_SFM_MAX; i++) {
        struct dsi_display_refresh_rate_cmd_set *cmd = &panel->nt_cmd_sets[i];
        const char *value = NULL;
        u32 capacity = i < DSI_CMD_30HZ_DIMMING ?
            COMMAND_LENGTH_1_BYTE_SEND : COMMAND_LENGTH_2_BYTE_SEND;

        rc = nt_display_alloc_sfm_cmd_packets(cmd, capacity);
        if (rc)
            goto free_partial;

        rc = nt_utils->read_string(nt_utils->data, cmd_set_sfm_map[i], &value);
        if (rc || !value) {
            SDE_ERROR("sfm failed to parse set %d, rc=%d\n", i, rc);
            if (!rc)
                rc = -EINVAL;
            goto free_partial;
        }

        copied = strscpy(cmd->cmds, value, (size_t)cmd->count + 1);
        if (copied < 0) {
            SDE_ERROR("sfm command too long at set %d\n", i);
            rc = -E2BIG;
            goto free_partial;
        }
    }
    return 0;

free_partial:
    for (j = DSI_CMD_SET_FRAME; j <= i && j < DSI_CMD_SFM_MAX; j++) {
        kfree(panel->nt_cmd_sets[j].cmds);
        panel->nt_cmd_sets[j].cmds = NULL;
        panel->nt_cmd_sets[j].count = 0;
    }
    return rc;
}

int set_refresh_rate(struct sde_connector *sde_conn, int index)
{
    struct dsi_panel *panel = nt_sfm_panel(sde_conn);
    enum dsi_cmd_sfm_set_type commands[3];
    size_t lengths[3];
    const char *wire_cmds[3];
    size_t n = 0, i;

    if (!sde_conn || !panel)
        return -ENODEV;

    switch (index) {
    case 0:
        commands[n] = DSI_CMD_30HZ_DIMMING;
        lengths[n++] = COMMAND_LENGTH_2_BYTE_SEND;
        break;
    case 1:
        commands[n] = DSI_CMD_10HZ_DIMMING;
        lengths[n++] = COMMAND_LENGTH_2_BYTE_SEND;
        break;
    case 2:
        commands[n] = DSI_CMD_1HZ_DIMMING;
        lengths[n++] = COMMAND_LENGTH_2_BYTE_SEND;
        break;
    case 7:
        commands[n] = DSI_CMD_TE_FOLLOW_SOURCE;
        lengths[n++] = COMMAND_LENGTH_1_BYTE_SEND;
        commands[n] = DSI_CMD_60HZ_NODIMMING;
        lengths[n++] = COMMAND_LENGTH_2_BYTE_SEND;
        break;
    case 8:
        commands[n] = DSI_CMD_TE_NOTFOLLOW_SOURCE;
        lengths[n++] = COMMAND_LENGTH_1_BYTE_SEND;
        commands[n] = DSI_CMD_30HZ_NODIMMING;
        lengths[n++] = COMMAND_LENGTH_2_BYTE_SEND;
        break;
    case 9:
        commands[n] = DSI_CMD_24HZ_NODIMMING;
        lengths[n++] = COMMAND_LENGTH_2_BYTE_SEND;
        break;
    case 10:
        commands[n] = DSI_CMD_TE_NOTFOLLOW_SOURCE;
        lengths[n++] = COMMAND_LENGTH_1_BYTE_SEND;
        commands[n] = DSI_CMD_10HZ_NODIMMING;
        lengths[n++] = COMMAND_LENGTH_2_BYTE_SEND;
        break;
    case 11:
        commands[n] = DSI_CMD_1HZ_NODIMMING;
        lengths[n++] = COMMAND_LENGTH_2_BYTE_SEND;
        break;
    case 16:
        commands[n] = DSI_CMD_DISABLE_SKIP_FRAME_MODE;
        lengths[n++] = COMMAND_LENGTH_1_BYTE_SEND;
        break;
    default:
        return -EINVAL;
    }

    if (index != 16) {
        commands[n] = DSI_CMD_SET_FRAME;
        lengths[n++] = COMMAND_LENGTH_1_BYTE_SEND;
    }

    /* Reject incomplete DT command sets before touching the panel. */
    for (i = 0; i < n; i++) {
        if (!panel->nt_cmd_sets[commands[i]].cmds ||
            panel->nt_cmd_sets[commands[i]].count != lengths[i])
            return -EINVAL;
        wire_cmds[i] = panel->nt_cmd_sets[commands[i]].cmds;
    }

    return nt_sfm_tx_cmds(sde_conn, wire_cmds, lengths, n, index);
}

int get_refresh_rate(struct sde_connector *sde_conn)
{
    struct dsi_panel *panel = nt_sfm_panel(sde_conn);
    const char *cmds[2];
    const size_t lengths[2] = {COMMAND_LENGTH_GET_VALUE, COMMAND_LENGTH_GET_VALUE};
    u8 reg_2f, reg_6d[2];
    int rc;

    if (!panel)
        return -ENODEV;
    if (!panel->nt_cmd_sets[DSI_CMD_GET_REG2F].cmds ||
        panel->nt_cmd_sets[DSI_CMD_GET_REG2F].count != lengths[0] ||
        !panel->nt_cmd_sets[DSI_CMD_GET_REG6D].cmds ||
        panel->nt_cmd_sets[DSI_CMD_GET_REG6D].count != lengths[1])
        return -EINVAL;
    cmds[0] = panel->nt_cmd_sets[DSI_CMD_GET_REG2F].cmds;
    cmds[1] = panel->nt_cmd_sets[DSI_CMD_GET_REG6D].cmds;
    rc = nt_sfm_readback(sde_conn, cmds, lengths, &reg_2f, reg_6d);
    if (rc)
        return rc;
    if (reg_2f == 0x00 || reg_2f == 0x01)
        return 16;
    if (reg_2f != 0x30)
        return -EIO;

    if (reg_6d[1]) {
        switch (reg_6d[0]) {
        case 0x02: return 0;
        case 0x04: return 1;
        case 0x05: return 2;
        default: return -EIO;
        }
    }

    switch (reg_6d[0]) {
    case 0x00: return 7;
    case 0x06: return 8;
    case 0x03: return 9;
    case 0x07: return 10;
    case 0x05: return 11;
    default: return -EIO;
    }
}
