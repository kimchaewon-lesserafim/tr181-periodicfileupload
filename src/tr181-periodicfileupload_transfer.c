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
#include <string.h>
#include <debug/sahtrace.h>
#include <amxc/amxc.h>
#include <amxc/amxc_macros.h>
#include <amxp/amxp.h>
#include <amxd/amxd_dm.h>
#include <amxd/amxd_transaction.h>
#include <amxb/amxb.h>
#include <amxo/amxo.h>
#include "tr181-periodicfileupload.h"
#include "libperiodicfileupload.h"

#define ME "periodic-upload"

#define INCR_OBJ_PARAM(obj, param) (amxd_object_get_uint64_t(obj, param, NULL) + 1)

static const char* get_libpfu_state_mnemo(uint32_t state) {
    const char* mnemo[] = {"Idle", "Creating", "Uploading", "Success", "Error"};

    if(state >= (sizeof(mnemo) / sizeof(const char*))) {
        return "Error";
    }
    return mnemo[state];
}

static void transfer_stats_transac(amxd_object_t* transfer, const amxc_var_t* const data, amxd_trans_t* trans) {
    amxc_ts_t now;
    amxd_object_t* stats = amxd_dm_findf(periodic_fupload_get_dm(), "FileTransfer.Stats.");
    amxc_string_t typedstat;

    amxc_string_init(&typedstat, 0);
    amxc_ts_now(&now);
    amxd_trans_select_object(trans, transfer);
    switch(GET_UINT32(data, "State")) {
    case pfu_state_success:
        amxd_trans_set_amxc_ts_t(trans, "LastSuccess", &now);
        amxd_trans_set_uint64_t(trans, "SuccessCount", INCR_OBJ_PARAM(transfer, "SuccessCount"));
        amxd_trans_select_object(trans, stats);
        amxd_trans_set_uint64_t(trans, "TotalUploadSuccessful", INCR_OBJ_PARAM(stats, "TotalUploadSuccessful"));
        amxc_string_setf(&typedstat, "%sSuccessful", GET_CHAR(amxd_object_get_param_value(transfer, "Type"), NULL));
        amxd_trans_set_uint64_t(trans, amxc_string_get(&typedstat, 0), INCR_OBJ_PARAM(stats, amxc_string_get(&typedstat, 0)));
        break;
    case pfu_state_error:
        amxd_trans_set_amxc_ts_t(trans, "LastFailed", &now);
        amxd_trans_set_uint32_t(trans, "LastErrorCode", GET_UINT32(data, "Error"));
        amxd_trans_set_uint64_t(trans, "FailedCount", INCR_OBJ_PARAM(transfer, "FailedCount"));
        amxd_trans_select_object(trans, stats);
        amxd_trans_set_uint64_t(trans, "TotalUploadFailed", INCR_OBJ_PARAM(stats, "TotalUploadFailed"));
        amxc_string_setf(&typedstat, "%sFailed", GET_CHAR(amxd_object_get_param_value(transfer, "Type"), NULL));
        amxd_trans_set_uint64_t(trans, amxc_string_get(&typedstat, 0), INCR_OBJ_PARAM(stats, amxc_string_get(&typedstat, 0)));
        break;
    default:
        break;
    }
    amxc_string_clean(&typedstat);
}

static void transfer_cb(const amxc_var_t* const data, void* const priv) {
    amxd_object_t* transfer = (amxd_object_t*) priv;
    amxd_object_t* periodicupload = NULL;
    amxd_trans_t trans;
    periodicfileupload_state_t state;

    when_null(transfer, exit);
    when_null(data, exit);
    state = GET_UINT32(data, "State");
    amxd_trans_init(&trans);
    amxd_trans_select_object(&trans, transfer);
    amxd_trans_set_attr(&trans, amxd_tattr_change_ro, true);
    amxd_trans_set_cstring_t(&trans, "Status", get_libpfu_state_mnemo(state));
    if(GET_ARG(data, "NextTransfer") != NULL) {
        periodicupload = amxd_object_findf(transfer, "PeriodicUpload");
        amxd_trans_select_object(&trans, periodicupload);
        amxd_trans_set_cstring_t(&trans, "NextTransferDate", GET_CHAR(data, "NextTransfer"));
    }
    if((state == pfu_state_success) || (state == pfu_state_error)) {
        transfer_stats_transac(transfer, data, &trans);
    }
    amxd_trans_apply(&trans, periodic_fupload_get_dm());
    amxd_trans_clean(&trans);
exit:
    return;
}

void register_transfer(amxd_object_t* instance) {
    const char* script = NULL;
    const char* id = amxd_object_get_name(instance, AMXD_OBJECT_NAMED);
    amxd_object_t* periodicupload_obj = amxd_object_findf(instance, "PeriodicUpload");

    periodicfileupload_register_file(id,
                                     GET_CHAR(amxd_object_get_param_value(instance, "FilePath"), NULL),
                                     GET_CHAR(amxd_object_get_param_value(instance, "ProfileReference"), NULL));

    if(strcmp(GET_CHAR(amxd_object_get_param_value(instance, "Type"), NULL), "PeriodicUpload") == 0) {
        amxc_ts_t* time_reference = amxd_object_get_amxc_ts_t(periodicupload_obj, "TimeReference", NULL);
        periodicfileupload_set_interval(id, amxd_object_get_uint32_t(periodicupload_obj, "Interval", NULL), time_reference);
        free(time_reference);
    }
    script = GET_CHAR(amxd_object_get_param_value(instance, "PreHookScript"), NULL);
    if(script && *script) {
        periodicfileupload_preupload_cb(id, periodicfileupload_exec_script_cb, (void*) script);
    }
    script = GET_CHAR(amxd_object_get_param_value(instance, "PostHookScript"), NULL);
    if(script && *script) {
        periodicfileupload_postupload_cb(id, periodicfileupload_exec_script_cb, (void*) script);
    }
    periodicfileupload_set_transfer_cb(id, transfer_cb, instance);
    periodicfileupload_start(id);
}

void _dm_transfer_added(UNUSED const char* const sig_name,
                        const amxc_var_t* const data,
                        UNUSED void* const priv) {
    amxd_object_t* file = amxd_dm_signal_get_object(periodic_fupload_get_dm(), data);
    amxd_object_t* instance = amxd_object_get_instance(file, NULL, GET_UINT32(data, "index"));

    if((instance == NULL) || !periodic_fupload_enabled() ||
       (amxd_object_get_bool(instance, "Enable", NULL) == false)) {
        return;
    }
    SAH_TRACEZ_NOTICE(ME, "New transfer (%s) has been added", amxd_object_get_name(instance, AMXD_OBJECT_NAMED));
    if(strcmp(GET_CHAR(amxd_object_get_param_value(instance, "Type"), NULL), "PeriodicUpload") == 0) {
        register_transfer(instance);
    }
}

void _dm_transfer_changed(UNUSED const char* const sig_name,
                          const amxc_var_t* const data,
                          UNUSED void* const priv) {
    amxd_object_t* file = amxd_dm_signal_get_object(periodic_fupload_get_dm(), data);

    if((file == NULL) || !periodic_fupload_enabled()) {
        return;
    }
    SAH_TRACEZ_NOTICE(ME, "Transfer (%s) has changed", amxd_object_get_name(file, AMXD_OBJECT_NAMED));
    if((amxd_object_get_bool(file, "Enable", NULL) == false)) {
        if((GETP_ARG(data, "parameters.Enable") != NULL) && (GETP_BOOL(data, "parameters.Enable.from") == true)) {
            periodicfileupload_deregister_file(amxd_object_get_name(file, AMXD_OBJECT_NAMED));
        }
        return;
    }
    if(strcmp(GET_CHAR(amxd_object_get_param_value(file, "Type"), NULL), "PeriodicUpload") == 0) {
        register_transfer(file);
    }
}

void _dm_transfer_status_done(UNUSED const char* const sig_name,
                              const amxc_var_t* const data,
                              UNUSED void* const priv) {
    amxd_object_t* file = amxd_dm_signal_get_object(periodic_fupload_get_dm(), data);
    amxd_trans_t trans;

    if(file == NULL) {
        return;
    }
    amxd_trans_init(&trans);
    amxd_trans_select_object(&trans, file);
    amxd_trans_set_attr(&trans, amxd_tattr_change_ro, true);
    amxd_trans_set_cstring_t(&trans, "Status", "Idle");
    amxd_trans_apply(&trans, periodic_fupload_get_dm());
    amxd_trans_clean(&trans);
}

amxd_status_t _dm_transfer_destroyed(amxd_object_t* object,
                                     UNUSED amxd_param_t* param,
                                     amxd_action_t reason,
                                     UNUSED const amxc_var_t* const args,
                                     amxc_var_t* const retval,
                                     UNUSED void* priv) {
    amxd_status_t status = amxd_status_ok;

    if(reason != action_object_destroy) {
        status = amxd_status_function_not_implemented;
        goto leave;
    }
    SAH_TRACEZ_NOTICE(ME, "Transfer %s has been removed", amxd_object_get_name(object, AMXD_OBJECT_NAMED));
    periodicfileupload_deregister_file(amxd_object_get_name(object, AMXD_OBJECT_NAMED));
    amxc_var_clean(retval);
leave:
    return status;
}

void _dm_transfer_on_demand(UNUSED const char* const sig_name,
                            const amxc_var_t* const data,
                            UNUSED void* const priv) {
    amxd_object_t* object = amxd_dm_signal_get_object(periodic_fupload_get_dm(), data);
    amxd_object_t* file = amxd_object_get_parent(object);
    amxd_trans_t trans;

    if(file == NULL) {
        return;
    }
    amxd_trans_init(&trans);
    amxd_trans_select_object(&trans, object);
    amxd_trans_set_bool(&trans, "Trigger", false);
    amxd_trans_apply(&trans, periodic_fupload_get_dm());
    amxd_trans_clean(&trans);
    if(!periodic_fupload_enabled() ||
       !amxd_object_get_bool(file, "Enable", NULL) ||
       (strcmp(GET_CHAR(amxd_object_get_param_value(file, "Type"), NULL), "OnDemandUpload") != 0)) {
        return;
    }
    register_transfer(file);
}