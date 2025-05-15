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
#include <debug/sahtrace.h>
#include <amxc/amxc.h>
#include <amxc/amxc_macros.h>
#include <amxp/amxp.h>
#include <amxd/amxd_dm.h>
#include <amxb/amxb.h>
#include <amxo/amxo.h>
#include "tr181-periodicfileupload.h"
#include "libperiodicfileupload.h"

#define ME "periodic-upload"

void _dm_transfer_added(UNUSED const char* const sig_name,
                        const amxc_var_t* const data,
                        UNUSED void* const priv) {
    amxd_object_t* file = amxd_dm_signal_get_object(periodic_fupload_get_dm(), data);
    amxd_object_t* instance = amxd_object_get_instance(file, NULL, GET_UINT32(data, "index"));
    const char* script = NULL;

    if(!periodic_fupload_enabled() ||
       (amxd_object_get_bool(instance, "Enable", NULL) == false)) {
        return;
    }
    SAH_TRACEZ_NOTICE(ME, "New transfer (%s) has been added", amxd_object_get_name(instance, AMXD_OBJECT_NAMED));
    periodicfileupload_register_file(amxd_object_get_name(instance, AMXD_OBJECT_NAMED),
                                     GET_CHAR(amxd_object_get_param_value(instance, "FilePath"), NULL),
                                     GET_CHAR(amxd_object_get_param_value(instance, "ProfileReferences"), NULL));
    periodicfileupload_set_interval(amxd_object_get_name(instance, AMXD_OBJECT_NAMED), amxd_object_get_uint32_t(instance, "UploadInterval", NULL));
    script = GET_CHAR(amxd_object_get_param_value(instance, "PreHookScript"), NULL);
    if(script && *script) {
        periodicfileupload_preupload_cb(amxd_object_get_name(instance, AMXD_OBJECT_NAMED), periodicfileupload_exec_script_cb, (void*) script);
    }
    script = GET_CHAR(amxd_object_get_param_value(instance, "PostHookScript"), NULL);
    if(script && *script) {
        periodicfileupload_postupload_cb(amxd_object_get_name(instance, AMXD_OBJECT_NAMED), periodicfileupload_exec_script_cb, (void*) script);
    }
    periodicfileupload_start(amxd_object_get_name(instance, AMXD_OBJECT_NAMED));
}

void _dm_transfer_changed(UNUSED const char* const sig_name,
                          const amxc_var_t* const data,
                          UNUSED void* const priv) {
    amxd_object_t* file = amxd_dm_signal_get_object(periodic_fupload_get_dm(), data);
    const char* script = NULL;

    if(!periodic_fupload_enabled()) {
        return;
    }
    SAH_TRACEZ_NOTICE(ME, "Transfer (%s) has changed", amxd_object_get_name(file, AMXD_OBJECT_NAMED));
    if((amxd_object_get_bool(file, "Enable", NULL) == false)) {
        if((GETP_ARG(data, "parameters.Enable") != NULL) && (GETP_BOOL(data, "parameters.Enable.from") == true)) {
            periodicfileupload_deregister_file(amxd_object_get_name(file, AMXD_OBJECT_NAMED));
        }
        return;
    }
    periodicfileupload_register_file(amxd_object_get_name(file, AMXD_OBJECT_NAMED),
                                     GET_CHAR(amxd_object_get_param_value(file, "FilePath"), NULL),
                                     GET_CHAR(amxd_object_get_param_value(file, "ProfileReferences"), NULL));
    periodicfileupload_set_interval(amxd_object_get_name(file, AMXD_OBJECT_NAMED), amxd_object_get_uint32_t(file, "UploadInterval", NULL));
    script = GET_CHAR(amxd_object_get_param_value(file, "PreHookScript"), NULL);
    if(script && *script) {
        periodicfileupload_preupload_cb(amxd_object_get_name(file, AMXD_OBJECT_NAMED), periodicfileupload_exec_script_cb, (void*) script);
    }
    script = GET_CHAR(amxd_object_get_param_value(file, "PostHookScript"), NULL);
    if(script && *script) {
        periodicfileupload_postupload_cb(amxd_object_get_name(file, AMXD_OBJECT_NAMED), periodicfileupload_exec_script_cb, (void*) script);
    }
    periodicfileupload_start(amxd_object_get_name(file, AMXD_OBJECT_NAMED));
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