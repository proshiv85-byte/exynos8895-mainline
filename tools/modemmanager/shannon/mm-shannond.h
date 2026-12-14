/* -*- Mode: C; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef MM_SHANNOND_H
#define MM_SHANNOND_H

#include <glib.h>

gchar *mm_shannond_request (const gchar  *command,
                            GError      **error);

#endif /* MM_SHANNOND_H */
