/* -*- Mode: C; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef MM_BEARER_SHANNON_H
#define MM_BEARER_SHANNON_H

#include "mm-base-bearer.h"
#include "mm-base-modem.h"

#define MM_TYPE_BEARER_SHANNON            (mm_bearer_shannon_get_type ())
#define MM_BEARER_SHANNON(obj)            (G_TYPE_CHECK_INSTANCE_CAST ((obj), MM_TYPE_BEARER_SHANNON, MMBearerShannon))
#define MM_BEARER_SHANNON_CLASS(klass)    (G_TYPE_CHECK_CLASS_CAST ((klass),  MM_TYPE_BEARER_SHANNON, MMBearerShannonClass))
#define MM_IS_BEARER_SHANNON(obj)         (G_TYPE_CHECK_INSTANCE_TYPE ((obj), MM_TYPE_BEARER_SHANNON))

typedef struct _MMBearerShannon MMBearerShannon;
typedef struct _MMBearerShannonClass MMBearerShannonClass;

struct _MMBearerShannon {
    MMBaseBearer parent;
};

struct _MMBearerShannonClass {
    MMBaseBearerClass parent;
};

GType mm_bearer_shannon_get_type (void);

MMBaseBearer *mm_bearer_shannon_new (MMBaseModem        *modem,
                                     MMBearerProperties *config);

#endif /* MM_BEARER_SHANNON_H */
