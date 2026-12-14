/* -*- Mode: C; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Data bearer of Samsung Shannon modems. The CP only routes PDP contexts to
 * the rmnet interfaces when they are activated through the Samsung IPC
 * channel, which the shannond daemon owns (it also serves the CP's NV and
 * file requests). Ask shannond to bring the context up, on its control
 * socket, and wait for the IP configuration the CP sends for it. Context
 * <cid> is routed to rmnet<cid - 1>.
 */

#include <config.h>

#include <string.h>

#include "ModemManager.h"
#include "mm-log-object.h"
#include "mm-bearer-shannon.h"
#include "mm-shannond.h"

#define SHANNON_CID      1      /* the LTE default bearer, set up by shannond */
#define CONNECT_TIMEOUT  30     /* seconds for the CP's IP configuration */

G_DEFINE_TYPE (MMBearerShannon, mm_bearer_shannon, MM_TYPE_BASE_BEARER)

typedef struct {
    gchar  *address;
    gchar **dns;
} ShannonIpConfig;

static void
shannon_ip_config_free (ShannonIpConfig *ip)
{
    g_free (ip->address);
    g_strfreev (ip->dns);
    g_free (ip);
}

/* "ip <address> dns <server>..." or "none" */
static ShannonIpConfig *
shannond_pdp_info (guint cid, GError **error)
{
    g_autofree gchar  *command = g_strdup_printf ("pdp info %u", cid);
    g_autofree gchar  *reply = NULL;
    g_auto(GStrv)      words = NULL;
    ShannonIpConfig   *ip;
    guint              i;

    reply = mm_shannond_request (command, error);
    if (!reply)
        return NULL;
    words = g_strsplit (g_strstrip (reply), " ", -1);
    if (g_strv_length (words) < 3 || g_strcmp0 (words[0], "ip") ||
        g_strcmp0 (words[2], "dns"))
        return NULL;

    ip = g_new0 (ShannonIpConfig, 1);
    ip->address = g_strdup (words[1]);
    ip->dns = g_new0 (gchar *, g_strv_length (words) - 2);
    for (i = 3; words[i]; i++)
        ip->dns[i - 3] = g_strdup (words[i]);
    return ip;
}

static void
connect_thread (GTask        *task,
                gpointer      source,
                gpointer      task_data,
                GCancellable *cancellable)
{
    const gchar     *apn = task_data;
    g_autofree gchar *reply = NULL;
    g_autofree gchar *command = NULL;
    ShannonIpConfig *ip;
    GError          *error = NULL;
    gint64           deadline;

    if (apn && apn[0]) {
        command = g_strdup_printf ("pdp define %u %s", SHANNON_CID, apn);
        reply = mm_shannond_request (command, &error);
        if (!reply) {
            g_task_return_error (task, error);
            return;
        }
        g_clear_pointer (&reply, g_free);
        g_clear_pointer (&command, g_free);
    }

    /* already up (e.g. brought up by shannond itself)? */
    ip = shannond_pdp_info (SHANNON_CID, NULL);
    if (ip) {
        g_task_return_pointer (task, ip, (GDestroyNotify) shannon_ip_config_free);
        return;
    }

    command = g_strdup_printf ("pdp up %u", SHANNON_CID);
    reply = mm_shannond_request (command, &error);
    if (!reply) {
        g_task_return_error (task, error);
        return;
    }

    deadline = g_get_monotonic_time () + CONNECT_TIMEOUT * G_USEC_PER_SEC;
    while (g_get_monotonic_time () < deadline) {
        if (g_cancellable_is_cancelled (cancellable)) {
            g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_CANCELLED,
                                     "connection cancelled");
            return;
        }
        ip = shannond_pdp_info (SHANNON_CID, &error);
        if (error) {
            g_task_return_error (task, error);
            return;
        }
        if (ip) {
            g_task_return_pointer (task, ip, (GDestroyNotify) shannon_ip_config_free);
            return;
        }
        g_usleep (G_USEC_PER_SEC / 2);
    }
    g_task_return_new_error (task, MM_CORE_ERROR, MM_CORE_ERROR_TIMEOUT,
                             "no IP configuration from the CP for context %u", SHANNON_CID);
}

static void
disconnect_thread (GTask        *task,
                   gpointer      source,
                   gpointer      task_data,
                   GCancellable *cancellable)
{
    g_autofree gchar *command = g_strdup_printf ("pdp down %u", SHANNON_CID);
    g_autofree gchar *reply = NULL;
    GError           *error = NULL;

    reply = mm_shannond_request (command, &error);
    if (!reply)
        g_task_return_error (task, error);
    else
        g_task_return_boolean (task, TRUE);
}

/*****************************************************************************/
/* Connect */

static MMBearerConnectResult *
connect_finish (MMBaseBearer  *self,
                GAsyncResult  *res,
                GError       **error)
{
    return g_task_propagate_pointer (G_TASK (res), error);
}

static void
connect_thread_ready (MMBearerShannon *self,
                      GAsyncResult    *res,
                      GTask           *task)
{
    g_autoptr(MMBaseModem)       modem = NULL;
    g_autoptr(MMBearerIpConfig)  ipv4 = NULL;
    g_autofree gchar            *port_name = NULL;
    ShannonIpConfig             *ip;
    MMPort                      *data;
    GError                      *error = NULL;

    ip = g_task_propagate_pointer (G_TASK (res), &error);
    if (!ip) {
        g_task_return_error (task, error);
        g_object_unref (task);
        return;
    }

    g_object_get (self, MM_BASE_BEARER_MODEM, &modem, NULL);
    port_name = g_strdup_printf ("rmnet%u", SHANNON_CID - 1);
    data = modem ? mm_base_modem_peek_port (modem, port_name) : NULL;
    if (!data) {
        g_task_return_new_error (task, MM_CORE_ERROR, MM_CORE_ERROR_NOT_FOUND,
                                 "no data port %s", port_name);
        g_object_unref (task);
        shannon_ip_config_free (ip);
        return;
    }

    mm_obj_info (self, "context %u up on %s: %s", SHANNON_CID, port_name, ip->address);
    ipv4 = mm_bearer_ip_config_new ();
    mm_bearer_ip_config_set_method (ipv4, MM_BEARER_IP_METHOD_STATIC);
    mm_bearer_ip_config_set_address (ipv4, ip->address);
    mm_bearer_ip_config_set_prefix (ipv4, 32);
    mm_bearer_ip_config_set_dns (ipv4, (const gchar **) ip->dns);
    shannon_ip_config_free (ip);

    g_task_return_pointer (task,
                           mm_bearer_connect_result_new (data, ipv4, NULL),
                           (GDestroyNotify) mm_bearer_connect_result_unref);
    g_object_unref (task);
}

static void
_connect (MMBaseBearer        *self,
          GCancellable        *cancellable,
          GAsyncReadyCallback  callback,
          gpointer             user_data)
{
    MMBearerProperties *config;
    GTask              *task;
    GTask              *thread;

    task = g_task_new (self, cancellable, callback, user_data);
    config = mm_base_bearer_peek_config (self);

    thread = g_task_new (self, cancellable, (GAsyncReadyCallback) connect_thread_ready, task);
    g_task_set_task_data (thread,
                          g_strdup (config ? mm_bearer_properties_get_apn (config) : NULL),
                          g_free);
    g_task_run_in_thread (thread, connect_thread);
    g_object_unref (thread);
}

/*****************************************************************************/
/* Disconnect */

static gboolean
disconnect_finish (MMBaseBearer  *self,
                   GAsyncResult  *res,
                   GError       **error)
{
    return g_task_propagate_boolean (G_TASK (res), error);
}

static void
disconnect (MMBaseBearer        *self,
            GAsyncReadyCallback  callback,
            gpointer             user_data)
{
    GTask *task;

    task = g_task_new (self, NULL, callback, user_data);
    g_task_run_in_thread (task, disconnect_thread);
    g_object_unref (task);
}

/*****************************************************************************/

MMBaseBearer *
mm_bearer_shannon_new (MMBaseModem        *modem,
                       MMBearerProperties *config)
{
    MMBaseBearer *bearer;

    bearer = g_object_new (MM_TYPE_BEARER_SHANNON,
                           MM_BASE_BEARER_MODEM, modem,
                           MM_BASE_BEARER_CONFIG, config,
                           NULL);
    mm_base_bearer_export (bearer);
    return bearer;
}

static void
mm_bearer_shannon_init (MMBearerShannon *self)
{
}

static void
mm_bearer_shannon_class_init (MMBearerShannonClass *klass)
{
    MMBaseBearerClass *base_bearer_class = MM_BASE_BEARER_CLASS (klass);

    base_bearer_class->connect = _connect;
    base_bearer_class->connect_finish = connect_finish;
    base_bearer_class->disconnect = disconnect;
    base_bearer_class->disconnect_finish = disconnect_finish;
}
