/*
 * Copyright 2026 yubi-OS Contributors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <config.h>

#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

#include "cc-system-trust-panel.h"
#include "cc-system-trust-resources.h"

struct _CcSystemTrustPanel {
    CcPanel parent_instance;

    GtkWidget *chain_overlay;
    GtkWidget *connector_canvas;

    GtkWidget *firmware_emblem;
    GtkWidget *firmware_status_icon;
    GtkLabel  *firmware_status_label;
    GtkLabel  *firmware_detail_label;

    GtkWidget *boot_emblem;
    GtkWidget *boot_status_icon;
    GtkLabel  *boot_status_label;
    GtkLabel  *boot_detail_label;

    GtkWidget *owner_emblem;
    GtkWidget *owner_status_icon;
    GtkLabel  *owner_status_label;
    GtkLabel  *owner_detail_label;

    GtkRevealer *details_revealer;
    GtkImage    *details_chevron;
};

CC_PANEL_REGISTER (CcSystemTrustPanel, cc_system_trust_panel)

static void
draw_vertical_segment (cairo_t *cr,
                       double   x,
                       double   y1,
                       double   y2,
                       double   r1, double g1, double b1,
                       double   r2, double g2, double b2)
{
    cairo_pattern_t *grad;

    if (y2 <= y1 + 2.0)
        return;

    grad = cairo_pattern_create_linear (x, y1, x, y2);
    cairo_pattern_add_color_stop_rgba (grad, 0.0, r1, g1, b1, 0.95);
    cairo_pattern_add_color_stop_rgba (grad, 1.0, r2, g2, b2, 0.95);

    cairo_save (cr);
    cairo_set_source (cr, grad);
    cairo_set_line_width (cr, 2.0);
    cairo_move_to (cr, x, y1);
    cairo_line_to (cr, x, y2);
    cairo_stroke (cr);

    cairo_set_source_rgba (cr, r2, g2, b2, 1.0);
    cairo_arc (cr, x, y2, 2.6, 0, 2 * G_PI);
    cairo_fill (cr);
    cairo_restore (cr);

    cairo_pattern_destroy (grad);
}

static void
draw_connectors_cb (GtkDrawingArea *area,
                    cairo_t        *cr,
                    int             width,
                    int             height,
                    gpointer        user_data)
{
    CcSystemTrustPanel *self = CC_SYSTEM_TRUST_PANEL (user_data);
    graphene_rect_t b1, b2, b3;

    if (!gtk_widget_compute_bounds (self->firmware_emblem, GTK_WIDGET (area), &b1) ||
        !gtk_widget_compute_bounds (self->boot_emblem, GTK_WIDGET (area), &b2) ||
        !gtk_widget_compute_bounds (self->owner_emblem, GTK_WIDGET (area), &b3))
        return;

    double x = b1.origin.x + (b1.size.width * 0.5);
    draw_vertical_segment (cr,
                           x,
                           b1.origin.y + b1.size.height + 2.0,
                           b2.origin.y - 2.0,
                           0.92, 0.42, 1.00,
                           0.34, 0.56, 1.00);
    draw_vertical_segment (cr,
                           x,
                           b2.origin.y + b2.size.height + 2.0,
                           b3.origin.y - 2.0,
                           0.34, 0.56, 1.00,
                           0.15, 0.88, 1.00);
}

static void
apply_status_badge (GtkWidget   *icon,
                    GtkLabel    *label,
                    const gchar *status_text,
                    const gchar *state_class)
{
    gboolean is_error;

    /* Clear every badge state first so repeated probes (e.g. on "map")
     * never stack stale classes on the same widget. */
    gtk_widget_remove_css_class (icon, "verified");
    gtk_widget_remove_css_class (icon, "warning");
    gtk_widget_remove_css_class (icon, "error");
    gtk_widget_remove_css_class (icon, "failed");

    if (state_class == NULL || *state_class == '\0')
        state_class = "warning";

    is_error = (g_strcmp0 (state_class, "error") == 0 ||
                g_strcmp0 (state_class, "failed") == 0);

    gtk_widget_add_css_class (icon, state_class);
    /* "error" shares the red .yubios-trust-badge.failed style */
    if (g_strcmp0 (state_class, "error") == 0)
        gtk_widget_add_css_class (icon, "failed");

    if (g_strcmp0 (state_class, "verified") == 0)
        gtk_image_set_from_icon_name (GTK_IMAGE (icon), "object-select-symbolic");
    else if (is_error)
        gtk_image_set_from_icon_name (GTK_IMAGE (icon), "window-close-symbolic");
    else
        gtk_image_set_from_icon_name (GTK_IMAGE (icon), "dialog-warning-symbolic");

    gtk_label_set_text (label, status_text);
}

static gboolean
read_efivar_byte (const gchar *glob_prefix, guint8 *out_val)
{
    g_autoptr(GDir) dir = NULL;
    const gchar *name;

    dir = g_dir_open ("/sys/firmware/efi/efivars", 0, NULL);
    if (!dir)
        return FALSE;

    while ((name = g_dir_read_name (dir)) != NULL) {
        if (g_str_has_prefix (name, glob_prefix)) {
            g_autofree gchar *path = g_build_filename ("/sys/firmware/efi/efivars", name, NULL);
            g_autofree guint8 *buf = NULL;
            gsize len = 0;
            if (g_file_get_contents (path, (gchar **) &buf, &len, NULL) && len >= 5) {
                *out_val = buf[4];
                return TRUE;
            }
        }
    }
    return FALSE;
}

static gboolean
file_has_content (const gchar *path)
{
    GStatBuf st;

    if (g_stat (path, &st) != 0)
        return FALSE;
    return st.st_size > 0;
}

/* /etc/yubico/u2f_keys: "<user>:<cred>[:<cred>...]" (non-comment) */
static gboolean
u2f_keys_has_user (const gchar *path, const gchar *user)
{
    g_autofree gchar *contents = NULL;
    g_auto(GStrv) lines = NULL;

    if (!g_file_get_contents (path, &contents, NULL, NULL) || contents == NULL)
        return FALSE;

    lines = g_strsplit (contents, "\n", -1);
    for (guint i = 0; lines[i] != NULL; i++) {
        const gchar *line = lines[i];
        const gchar *colon;

        while (*line == ' ' || *line == '\t')
            line++;
        if (*line == '\0' || *line == '#')
            continue;

        colon = strchr (line, ':');
        if (colon == NULL || colon == line || colon[1] == '\0')
            continue;

        if ((gsize) (colon - line) == strlen (user) &&
            strncmp (line, user, (gsize) (colon - line)) == 0)
            return TRUE;
    }
    return FALSE;
}

/* /var/lib/yubiOS/.pam-u2f-enrolled: one username per line (non-secret) */
static gboolean
u2f_marker_has_user (const gchar *path, const gchar *user)
{
    g_autofree gchar *contents = NULL;
    g_auto(GStrv) lines = NULL;

    if (!g_file_get_contents (path, &contents, NULL, NULL) || contents == NULL)
        return FALSE;

    lines = g_strsplit (contents, "\n", -1);
    for (guint i = 0; lines[i] != NULL; i++) {
        g_autofree gchar *name = g_strstrip (g_strdup (lines[i]));

        if (*name == '\0' || *name == '#')
            continue;
        if (g_strcmp0 (name, user) == 0)
            return TRUE;
    }
    return FALSE;
}

/* Mirrors usr/lib/yubiOS/system-trust-status.sh root-mount parser */
static gboolean
root_is_composefs (const gchar *mounts)
{
    g_auto(GStrv) lines = NULL;

    if (mounts == NULL)
        return FALSE;

    lines = g_strsplit (mounts, "\n", -1);
    for (guint i = 0; lines[i] != NULL; i++) {
        g_auto(GStrv) fields = g_strsplit (lines[i], " ", 5);
        const gchar *source, *target, *fstype, *opts;

        if (g_strv_length (fields) < 4)
            continue;

        source = fields[0];
        target = fields[1];
        fstype = fields[2];
        opts   = fields[3];

        if (g_strcmp0 (target, "/") != 0 && g_strcmp0 (target, "/sysroot") != 0)
            continue;

        if (strstr (source, "composefs") != NULL ||
            g_strcmp0 (fstype, "composefs") == 0 ||
            strstr (opts, "verity") != NULL)
            return TRUE;
    }
    return FALSE;
}

static void
probe_runtime_trust_fallback (CcSystemTrustPanel *self)
{
    /* ── Firmware ── */
    guint8 sb_val = 0, setup_val = 1;
    gboolean has_sb = read_efivar_byte ("SecureBoot-", &sb_val);
    gboolean has_setup = read_efivar_byte ("SetupMode-", &setup_val);
    gboolean has_tpm = g_file_test ("/dev/tpmrm0", G_FILE_TEST_EXISTS) ||
                       g_file_test ("/dev/tpm0", G_FILE_TEST_EXISTS);

    if (has_sb && sb_val == 1 && has_setup && setup_val == 0) {
        apply_status_badge (self->firmware_status_icon, self->firmware_status_label, _("Verified"), "verified");
        gtk_label_set_text (self->firmware_detail_label,
                            has_tpm ? "UEFI SecureBoot=1, SetupMode=0, TPM/fTPM active"
                                    : "UEFI SecureBoot=1, SetupMode=0");
    } else if (has_setup && setup_val == 1) {
        apply_status_badge (self->firmware_status_icon, self->firmware_status_label, _("Setup Mode"), "warning");
        gtk_label_set_text (self->firmware_detail_label, "UEFI SetupMode=1 (awaiting owner key enrollment)");
    } else {
        g_autofree gchar *fw_unknown = g_strdup_printf ("UEFI SecureBoot=%s, SetupMode=%s",
                                                        has_sb ? (sb_val ? "1" : "0") : "unknown",
                                                        has_setup ? (setup_val ? "1" : "0") : "unknown");
        apply_status_badge (self->firmware_status_icon, self->firmware_status_label, _("Unverified"), "warning");
        gtk_label_set_text (self->firmware_detail_label, fw_unknown);
    }

    /* ── Boot image ── */
    g_autofree gchar *cmdline = NULL;
    g_autofree gchar *mounts = NULL;
    gboolean has_composefs_karg = FALSE;
    gboolean has_composefs_mount = FALSE;

    if (g_file_get_contents ("/proc/cmdline", &cmdline, NULL, NULL) && cmdline != NULL)
        has_composefs_karg = (strstr (cmdline, "composefs=") != NULL);
    if (g_file_get_contents ("/proc/mounts", &mounts, NULL, NULL) && mounts != NULL)
        has_composefs_mount = root_is_composefs (mounts);

    if (has_composefs_karg && has_composefs_mount) {
        apply_status_badge (self->boot_status_icon, self->boot_status_label, _("Verified"), "verified");
        gtk_label_set_text (self->boot_detail_label,
                            "composefs digest pinned in kernel cmdline; / mounted as composefs");
    } else if (has_composefs_karg) {
        apply_status_badge (self->boot_status_icon, self->boot_status_label, _("Unverified"), "warning");
        gtk_label_set_text (self->boot_detail_label, "composefs= in /proc/cmdline, but composefs root mount not verified");
    } else {
        apply_status_badge (self->boot_status_icon, self->boot_status_label, _("Unmeasured"), "warning");
        gtk_label_set_text (self->boot_detail_label, "No composefs root mount or kernel cmdline digest");
    }

    /* ── Owner key (paths and rule 1:1 with system-trust-status.sh) ── */
    const gchar *user = g_get_user_name ();
    gboolean enrolled = g_file_test ("/var/lib/yubiOS/.enrolled", G_FILE_TEST_EXISTS);
    gboolean has_piv = file_has_content ("/var/lib/yubiOS/secureboot/db.crt") ||
                       file_has_content ("/var/lib/yubiOS/secureboot/yubiOS-db.cer") ||
                       file_has_content ("/var/lib/yubiOS/sb/db.crt");
    gboolean has_u2f = u2f_keys_has_user ("/etc/yubico/u2f_keys", user) ||
                       u2f_marker_has_user ("/var/lib/yubiOS/.pam-u2f-enrolled", user);
    gboolean has_luks = g_file_test ("/var/lib/yubiOS/.luks-enrolled", G_FILE_TEST_EXISTS);
    gboolean has_homed = g_file_test ("/var/lib/yubiOS/.homed-enrolled", G_FILE_TEST_EXISTS);
    g_autoptr(GPtrArray) parts = g_ptr_array_new ();
    g_autofree gchar *owner_detail = NULL;

    if (enrolled)
        g_ptr_array_add (parts, (gpointer) "enrolled=yes");
    if (has_u2f)
        g_ptr_array_add (parts, (gpointer) "PAM-U2F=enrolled");
    if (has_piv)
        g_ptr_array_add (parts, (gpointer) "PIV-9a=enrolled");
    if (has_luks)
        g_ptr_array_add (parts, (gpointer) "LUKS-FIDO2=enrolled");
    if (has_homed)
        g_ptr_array_add (parts, (gpointer) "homed-FIDO2=enrolled");
    g_ptr_array_add (parts, NULL);

    if (parts->len > 1)
        owner_detail = g_strjoinv (" ", (gchar **) parts->pdata);
    else
        owner_detail = g_strdup ("No owner key markers found");

    if (enrolled && (has_u2f || has_piv))
        apply_status_badge (self->owner_status_icon, self->owner_status_label, _("Verified"), "verified");
    else if (enrolled || has_u2f || has_piv)
        apply_status_badge (self->owner_status_icon, self->owner_status_label, _("Partial"), "warning");
    else
        apply_status_badge (self->owner_status_icon, self->owner_status_label, _("Not Enrolled"), "error");

    gtk_label_set_text (self->owner_detail_label, owner_detail);
}

static void
probe_runtime_trust (CcSystemTrustPanel *self)
{
    const gchar *override_file = g_getenv ("YUBIOS_SYSTEM_TRUST_STATUS_FILE");
    const gchar *helper_path = "/usr/lib/yubiOS/system-trust-status.sh";
    g_autofree gchar *helper_out = NULL;
    gboolean have_output = FALSE;

    if (override_file && g_file_test (override_file, G_FILE_TEST_IS_REGULAR)) {
        have_output = g_file_get_contents (override_file, &helper_out, NULL, NULL);
    } else if (g_file_test (helper_path, G_FILE_TEST_IS_EXECUTABLE)) {
        gchar *argv[] = { (gchar *) helper_path, NULL };
        gint wait_status = 0;
        gboolean spawn_ok;

        spawn_ok = g_spawn_sync (NULL,
                                 argv,
                                 NULL,
                                 G_SPAWN_STDERR_TO_DEV_NULL,
                                 NULL,
                                 NULL,
                                 &helper_out,
                                 NULL,
                                 &wait_status,
                                 NULL);
        /* Only trust helper output when it exited 0 */
        have_output = spawn_ok && g_spawn_check_wait_status (wait_status, NULL);
    }

    if (have_output && helper_out != NULL && *helper_out != '\0') {
        g_auto(GStrv) lines = g_strsplit (helper_out, "\n", -1);
        g_autofree gchar *fw_status = NULL;
        g_autofree gchar *fw_class  = NULL;
        g_autofree gchar *fw_detail = NULL;
        g_autofree gchar *bt_status = NULL;
        g_autofree gchar *bt_class  = NULL;
        g_autofree gchar *bt_detail = NULL;
        g_autofree gchar *ow_status = NULL;
        g_autofree gchar *ow_class  = NULL;
        g_autofree gchar *ow_detail = NULL;

        for (guint i = 0; lines[i] != NULL; i++) {
            const gchar *line = lines[i];
            gchar **slot = NULL;
            const gchar *prefix = NULL;

            if (g_str_has_prefix (line, "FIRMWARE_STATUS="))
                { slot = &fw_status; prefix = "FIRMWARE_STATUS="; }
            else if (g_str_has_prefix (line, "FIRMWARE_CLASS="))
                { slot = &fw_class; prefix = "FIRMWARE_CLASS="; }
            else if (g_str_has_prefix (line, "FIRMWARE_DETAIL="))
                { slot = &fw_detail; prefix = "FIRMWARE_DETAIL="; }
            else if (g_str_has_prefix (line, "BOOT_IMAGE_STATUS="))
                { slot = &bt_status; prefix = "BOOT_IMAGE_STATUS="; }
            else if (g_str_has_prefix (line, "BOOT_IMAGE_CLASS="))
                { slot = &bt_class; prefix = "BOOT_IMAGE_CLASS="; }
            else if (g_str_has_prefix (line, "BOOT_IMAGE_DETAIL="))
                { slot = &bt_detail; prefix = "BOOT_IMAGE_DETAIL="; }
            else if (g_str_has_prefix (line, "OWNER_KEY_STATUS="))
                { slot = &ow_status; prefix = "OWNER_KEY_STATUS="; }
            else if (g_str_has_prefix (line, "OWNER_KEY_CLASS="))
                { slot = &ow_class; prefix = "OWNER_KEY_CLASS="; }
            else if (g_str_has_prefix (line, "OWNER_KEY_DETAIL="))
                { slot = &ow_detail; prefix = "OWNER_KEY_DETAIL="; }

            if (slot != NULL) {
                g_free (*slot);
                *slot = g_strdup (line + strlen (prefix));
            }
        }

        if (fw_status && *fw_status && bt_status && *bt_status && ow_status && *ow_status) {
            apply_status_badge (self->firmware_status_icon,
                                self->firmware_status_label,
                                fw_status,
                                (fw_class && *fw_class) ? fw_class : "warning");
            apply_status_badge (self->boot_status_icon,
                                self->boot_status_label,
                                bt_status,
                                (bt_class && *bt_class) ? bt_class : "warning");
            apply_status_badge (self->owner_status_icon,
                                self->owner_status_label,
                                ow_status,
                                (ow_class && *ow_class) ? ow_class : "warning");
            gtk_label_set_text (self->firmware_detail_label, fw_detail ? fw_detail : "");
            gtk_label_set_text (self->boot_detail_label, bt_detail ? bt_detail : "");
            gtk_label_set_text (self->owner_detail_label, ow_detail ? ow_detail : "");
            return;
        }
    }

    /* Helper absent, failed, or incomplete: direct evidence probe */
    probe_runtime_trust_fallback (self);
}

static void
on_details_toggle_clicked_cb (CcSystemTrustPanel *self)
{
    gboolean revealed = gtk_revealer_get_reveal_child (self->details_revealer);
    gtk_revealer_set_reveal_child (self->details_revealer, !revealed);
    gtk_image_set_from_icon_name (self->details_chevron,
                                  !revealed ? "go-down-symbolic" : "go-next-symbolic");
}

static void
cc_system_trust_panel_class_init (CcSystemTrustPanelClass *klass)
{
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

    gtk_widget_class_set_template_from_resource (widget_class,
                                                 "/org/gnome/control-center/system-trust/cc-system-trust-panel.ui");

    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, chain_overlay);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, connector_canvas);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, firmware_emblem);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, firmware_status_icon);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, firmware_status_label);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, firmware_detail_label);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, boot_emblem);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, boot_status_icon);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, boot_status_label);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, boot_detail_label);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, owner_emblem);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, owner_status_icon);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, owner_status_label);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, owner_detail_label);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, details_revealer);
    gtk_widget_class_bind_template_child (widget_class, CcSystemTrustPanel, details_chevron);

    gtk_widget_class_bind_template_callback (widget_class, on_details_toggle_clicked_cb);
}

static void
cc_system_trust_panel_init (CcSystemTrustPanel *self)
{
    g_resources_register (cc_system_trust_get_resource ());

    gtk_widget_init_template (GTK_WIDGET (self));

    gtk_drawing_area_set_draw_func (GTK_DRAWING_AREA (self->connector_canvas),
                                    draw_connectors_cb,
                                    self,
                                    NULL);

    probe_runtime_trust (self);

    /* Re-probe whenever the panel is shown again so re-enrollment is
     * reflected live without restarting Settings. */
    g_signal_connect_swapped (self, "map", G_CALLBACK (probe_runtime_trust), self);
}
