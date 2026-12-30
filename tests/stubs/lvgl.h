// SPDX-License-Identifier: GPL-3.0-or-later
// The pad logic's headers name lv_obj_t in the panel's prototypes and use
// nothing of LVGL: the host test of the pad logic builds without it.
#pragma once
typedef struct _lv_obj_t lv_obj_t;
