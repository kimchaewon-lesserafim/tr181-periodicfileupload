/****************************************************************************
**
** SPDX-License-Identifier: BSD-2-Clause-Patent
**
** SPDX-FileCopyrightText: Copyright (c) 2025 SoftAtHome
**
** Redistribution and use in source and binary forms, with or without modification,
** are permitted provided that the following conditions are met:
**
** 1. Redistributions of source code must retain the above copyright notice,
** this list of conditions and the following disclaimer.
**
** 2. Redistributions in binary form must reproduce the above copyright notice,
** this list of conditions and the following disclaimer in the documentation
** and/or other materials provided with the distribution.
**
** Subject to the terms and conditions of this license, each copyright holder
** and contributor hereby grants to those receiving rights under this license
** a perpetual, worldwide, non-exclusive, no-charge, royalty-free, irrevocable
** (except for failure to satisfy the conditions of this license) patent license
** to make, have made, use, offer to sell, sell, import, and otherwise transfer
** this software, where such license applies only to those patent claims, already
** acquired or hereafter acquired, licensable by such copyright holder or contributor
** that are necessarily infringed by:
**
** (a) their Contribution(s) (the licensed copyrights of copyright holders and
** non-copyrightable additions of contributors, in source or binary form) alone;
** or
**
** (b) combination of their Contribution(s) with the work of authorship to which
** such Contribution(s) was added by such copyright holder or contributor, if,
** at the time the Contribution is added, such addition causes such combination
** to be necessarily infringed. The patent license shall not apply to any other
** combinations which include the Contribution.
**
** Except as expressly stated above, no rights or licenses from any copyright
** holder or contributor is granted under this license, whether expressly, by
** implication, estoppel or otherwise.
**
** DISCLAIMER
**
** THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
** AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
** IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
** ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDERS OR CONTRIBUTORS BE
** LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
** DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
** SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
** CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
** OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE
** USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
**
****************************************************************************/

#ifndef __PERIODICFILEUPLOAD_H__
#define __PERIODICFILEUPLOAD_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <amxc/amxc.h>
#include <amxp/amxp.h>
#include <libperiodicfileupload.h>

#define AMXB_GET_TIMEOUT 1
#define NEXT_TRANSFER_TIMER_STR_LEN 36
#define HTTP_RETRY_MAX_NB_INCR 10
#define HTTP_RETRY_WAIT_TIME_MULTIPLIER 2
#define AMXC_STRING_BEGIN 0
#define AMXB_GET_DEPTH 10
#define DEFAULT_PFU_INTERVAL 0
#define COMPRESSION_TMP_FOLDER "/tmp"
#define DEFAULT_PFU_TIMEREF "1970-01-01T00:00:00Z"

#define STRUCT_ARRAY_SIZE(array) (sizeof(array) / sizeof(*array))

typedef enum pfu_profile_status_e {
    pfu_profile_status_ok = 0,
    pfu_profile_status_disabled,
    pfu_profile_status_not_found,
    pfu_profile_status_unknown
} pfu_profile_status_t;

typedef struct pfu_file_s {
    char* id;
    char* file_url;
    char* profile_path;
    uint32_t interval;
    amxc_ts_t time_ref;
    pfu_profile_status_t status;
    periodicfileupload_cb_t preupload_cb;
    void* preupload_data;
    periodicfileupload_cb_t postupload_cb;
    void* postupload_data;
    periodicfileupload_transfer_cb_t transfer_cb;
    void* transfer_data;
    amxp_timer_t* upload_timer;
    uint32_t http_nb_retry;
    uint32_t http_retry_wait_time;
    uint32_t http_retry_time_multiplier;
    amxp_timer_t* http_retry_timer;
    amxc_string_t* compressed_name;
    amxc_llist_it_t lit;
} pfu_file_t;

void pfu_http_request(pfu_file_t* file, amxc_var_t* dm, bool is_retrying);
int pfu_post_transfer(pfu_file_t* file, periodicfileupload_state_t state, uint32_t error_code);
amxb_bus_ctx_t* get_periodicfileupload_bus(void);
int pfu_do_request(pfu_file_t* file, bool is_retrying);

#ifdef __cplusplus
}
#endif

#endif // __PERIODICFILEUPLOAD_H__