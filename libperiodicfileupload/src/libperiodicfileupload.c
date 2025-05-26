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

#define _GNU_SOURCE

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <amxc/amxc.h>
#include <amxc/amxc_macros.h>
#include <amxp/amxp.h>
#include <amxo/amxo.h>
#include <amxd/amxd_types.h>
#include <amxb/amxb.h>
#include <debug/sahtrace.h>
#include <debug/sahtrace_macros.h>
#include <filetransfer/filetransfer.h>
#include "libperiodicfileupload.h"
#include "periodicfileupload.h"

#define ME "libperiodicup"
#define str_empty(str) (str == NULL || str[0] == '\0')

static amxc_llist_t* _files = NULL;
static amxo_parser_t* _parser = NULL;

inline amxb_bus_ctx_t* get_periodicfileupload_bus(void) {
    return amxb_be_who_has("FileTransfer.");
}

static void fd_monitored_cb(int fd, UNUSED void* priv) {
    ftx_fd_event_handler(fd);
}

static int connection_cb(int fd, bool add) {
    int rv = 0;

    if(add) {
        rv = amxo_connection_add(_parser, fd, fd_monitored_cb, NULL, AMXO_LISTEN, NULL);
    } else {
        rv = amxo_connection_remove(_parser, fd);
    }
    return rv;
}

static pfu_file_t* get_file_by_id(const char* id) {
    pfu_file_t* found_file = NULL;

    when_str_empty(id, exit);
    amxc_llist_for_each(file_it, _files) {
        pfu_file_t* file = amxc_container_of(file_it, pfu_file_t, lit);
        if(file->id != NULL) {
            when_true_status(strcmp(file->id, id) == 0, exit, found_file = file);
        }
    }
exit:
    return found_file;
}

static void get_profile_dm(pfu_file_t* file, amxc_var_t* ret) {
    int rv;
    amxc_string_t dotted_path;

    amxc_string_init(&dotted_path, 0);
    when_null(file, exit);
    when_str_empty(file->profile_path, exit);
    when_null(ret, exit);
    when_null_trace(get_periodicfileupload_bus(), exit, ERROR, "Error while fetching %s dm. Has the library been init correctly?", file->profile_path);
    amxc_string_setf(&dotted_path, "%s.", file->profile_path);
    rv = amxb_get(get_periodicfileupload_bus(), amxc_string_get(&dotted_path, 0), 3, ret, 1);
    switch(rv) {
    case amxd_status_ok:
        file->status = (GET_BOOL(amxc_var_get_pathf(ret, AMXC_VAR_FLAG_DEFAULT, "0.'%s.'.", file->profile_path), "Enable") ?
                        pfu_profile_status_ok : pfu_profile_status_disabled);
        break;
    case amxd_status_object_not_found:
        file->status = pfu_profile_status_not_found;
        break;
    default:
        file->status = pfu_profile_status_unknown;
        SAH_TRACEZ_ERROR(ME, "Unknown error while fetching DM for %s (%d)", amxc_string_get(&dotted_path, 0), rv);
        break;
    }
exit:
    amxc_string_clean(&dotted_path);
    return;
}

static int64_t pfu_time_to_next_interval(pfu_file_t* file) {
    int64_t time_to_next_interval = -1;
    amxc_ts_t now;

    when_null(file, exit);
    when_false(file->interval != 0, exit);
    amxc_ts_now(&now);
    time_to_next_interval = (now.sec - file->time_ref.sec) % file->interval;
    time_to_next_interval = (time_to_next_interval < 0) ? (time_to_next_interval * -1) : (file->interval - time_to_next_interval) % file->interval;
    time_to_next_interval = (time_to_next_interval == 0) ? file->interval : time_to_next_interval;
exit:
    return time_to_next_interval;
}

static void pfu_file_next_transfer_time_to_str(pfu_file_t* file, char* next_transfer) {
    amxc_ts_t now;

    memset(next_transfer, 0, 36);
    when_null(file, exit);
    when_false(file->interval != 0, exit);
    amxc_ts_now(&now);
    now.sec += (amxp_timer_remaining_time(file->upload_timer) / 1000);
    amxc_ts_format_precision(&now, next_transfer, 36, 0);
exit:
    return;
}

static void pfu_transfer_cb(pfu_file_t* file, periodicfileupload_state_t state, uint32_t error_code) {
    char next_transfer[36] = {0};
    amxc_var_t data;

    when_null(file, exit);
    when_null(file->transfer_cb, exit);
    amxc_var_init(&data);
    amxc_var_set_type(&data, AMXC_VAR_ID_HTABLE);
    pfu_file_next_transfer_time_to_str(file, next_transfer);
    amxc_var_add_key(uint32_t, &data, "State", state);
    switch(state) {
    case pfu_state_error:
        amxc_var_add_key(uint32_t, &data, "Error", error_code);
    case pfu_state_idle:
    case pfu_state_success:
        if(!str_empty(next_transfer)) {
            amxc_var_add_key(cstring_t, &data, "NextTransfer", next_transfer);
        }
        break;
    default:
        break;
    }
    amxp_sigmngr_deferred_call(NULL, file->transfer_cb, &data, file->transfer_data);
    amxc_var_clean(&data);
exit:
    return;
}

static periodicfileupload_cb_status_t pfu_pre_transfer(pfu_file_t* file) {
    periodicfileupload_cb_status_t status = PFU_CB_ERROR;

    if(file->preupload_cb != NULL) {
        pfu_transfer_cb(file, pfu_state_creating, 0);
        status = file->preupload_cb(file->id, file->preupload_data);
        if(status == PFU_CB_DELAY) {
            goto exit;
        }
        when_failed_trace(status, exit, ERROR, "Preupload callback failed (%d)", status);
    }
    status = PFU_CB_OK;
exit:
    if(status == PFU_CB_ERROR) {
        pfu_transfer_cb(file, pfu_state_error, ftx_error_code_internal_error);
    }
    return status;
}

int pfu_post_transfer(pfu_file_t* file, periodicfileupload_state_t state, uint32_t error_code) {
    int rv = -1;

    if(file->interval != 0) {
        amxp_timer_start(file->upload_timer, pfu_time_to_next_interval(file) * 1000);
    }
    if(file->postupload_cb != NULL) {
        when_failed_trace(file->postupload_cb(file->id, file->postupload_data), exit, ERROR, "Postupload callback failed");
    }
    pfu_transfer_cb(file, state, error_code);
    rv = 0;
exit:
    return rv;
}


static int pfu_do_request(pfu_file_t* file) {
    amxc_var_t dm;
    amxc_var_t* profile_dm = NULL;
    int rv = -1;

    when_null(file, exit);
    amxc_var_init(&dm);
    get_profile_dm(file, &dm);
    when_false_trace(file->status == pfu_profile_status_ok, exit, ERROR, "Profile %s is either disable or unavailable (%d)", file->profile_path, file->status);
    profile_dm = amxc_var_get_pathf(&dm, AMXC_VAR_FLAG_DEFAULT, "0.'%s.'.", file->profile_path);
    pfu_transfer_cb(file, pfu_state_uploading, 0);
    if((strcmp(GET_CHAR(profile_dm, "Protocol"), "HTTP") == 0) ||
       (strcmp(GET_CHAR(profile_dm, "Protocol"), "HTTPS") == 0)) {
        pfu_http_request(file, &dm);
    }
    rv = 0;
exit:
    amxc_var_clean(&dm);
    return rv;
}

static void pfu_upload_timer_cb(UNUSED amxp_timer_t* timer, void* priv) {
    pfu_file_t* file = (pfu_file_t*) priv;
    amxc_var_t ret;

    amxc_var_init(&ret);
    when_null(file, exit);
    get_profile_dm(file, &ret);
    when_false_trace(file->status == pfu_profile_status_ok, exit, ERROR, "Profile %s is either disable or unavailable (%d)", file->profile_path, file->status);
    if(pfu_pre_transfer(file) == PFU_CB_OK) {
        pfu_do_request(file);
    }
exit:
    amxc_var_clean(&ret);
    return;
}

static void delete_file_from_it(amxc_llist_it_t* it) {
    pfu_file_t* file = NULL;

    when_null(it, exit);
    file = amxc_container_of(it, pfu_file_t, lit);
    when_null(file, exit);
    if(file->upload_timer != NULL) {
        amxp_timer_delete(&file->upload_timer);
    }
    free(file->file_url);
    file->file_url = NULL;
    free(file->profile_path);
    file->profile_path = NULL;
    free(file->id);
    file->id = NULL;
    free(file);
exit:
    return;
}

int periodicfileupload_init(amxo_parser_t* parser) {
    int rv = -1;

    when_true_status(_files != NULL, exit, rv = 0);
    when_null_trace(parser, exit, ERROR, "parser argument cannot be NULL");
    _parser = parser;
    when_null_trace(get_periodicfileupload_bus(), exit, ERROR, "Couldn't find bus for FileTransfer. (is tr181-periodicfileupload running?)");
    when_not_null(_files, exit);
    amxc_llist_new(&_files);
    when_null_trace(_files, exit, ERROR, "Couldn't allocate memory for list");
    rv = ftx_init(connection_cb);
    when_failed_trace(rv, exit, ERROR, "Couldn't initiate libfiletransfer (%d)", rv);
    SAH_TRACEZ_INFO(ME, "Lib periodicfileupload init");
exit:
    return rv;
}

void periodicfileupload_deinit(void) {
    if(_files != NULL) {
        amxc_llist_delete(&_files, delete_file_from_it);
        _parser = NULL;
        ftx_clean();
    }
}

int periodicfileupload_register_file(const char* id, const char* internal_path, const char* profile_path) {
    int rv = -1;
    pfu_file_t* file = NULL;

    when_null_trace(get_periodicfileupload_bus(), exit, ERROR, "Couldn't register file. (FileTransfer plugin started?)");
    when_str_empty_trace(id, exit, ERROR, "id (%p) cannot be null or empty", id);
    when_str_empty_trace(internal_path, exit, ERROR, "internal_path (%p) cannot be null or empty", internal_path);
    when_str_empty_trace(profile_path, exit, ERROR, "profile_path (%p) cannot be null or empty", profile_path);
    file = get_file_by_id(id);
    if(file == NULL) {
        file = malloc(sizeof(pfu_file_t));
        when_null_trace(file, exit, ERROR, "Couldn't allocation memory for new file");
        memset(file, 0, sizeof(pfu_file_t));
        amxc_llist_it_init(&file->lit);
        amxc_llist_append(_files, &file->lit);
    }
    file->id = (file->id != NULL) ? file->id : strdup(id);
    if((file->file_url != NULL) && (strcmp(file->file_url, internal_path) != 0)) {
        free(file->file_url);
        file->file_url = NULL;
    }
    file->file_url = (file->file_url != NULL) ? file->file_url : strdup(internal_path);
    if((file->profile_path != NULL) && (strcmp(file->profile_path, internal_path) != 0)) {
        free(file->profile_path);
        file->profile_path = NULL;
    }
    file->profile_path = (file->profile_path != NULL) ? file->profile_path : strdup(profile_path);
    file->interval = DEFAULT_PFU_INTERVAL;
    amxc_ts_parse(&file->time_ref, DEFAULT_PFU_TIMEREF, strlen(DEFAULT_PFU_TIMEREF));
    file->policy = DEFAULT_PFU_POLICY;
    rv = 0;
exit:
    return rv;
}

void periodicfileupload_deregister_file(const char* id) {
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    amxc_llist_it_take(&file->lit);
    delete_file_from_it(&file->lit);
exit:
    return;
}

int periodicfileupload_set_policy(const char* id, const char* policy) {
    int rv = -1;
    pfu_file_t* file = NULL;
    static const struct {const char* mnemo; pfu_policy_t value;} policy_tab[] = {
        {"Strict", pfu_policy_strict}
    };

    when_str_empty_trace(id, exit, ERROR, "id argument (%p) cannot be null or empty", id);
    when_str_empty_trace(policy, exit, ERROR, "policy argument (%p) cannot be null or empty", policy);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find ID (%s). Has it been registered already?", id);
    for(uint32_t i = 0; i < STRUCT_ARRAY_SIZE(policy_tab); ++i) {
        if(strcmp(policy, policy_tab[i].mnemo) == 0) {
            file->policy = policy_tab[i].value;
            rv = 0;
            goto exit;
        }
    }
    SAH_TRACEZ_ERROR(ME, "Unknown policy: %s", policy);
exit:
    return rv;
}

int periodicfileupload_set_interval(const char* id, uint32_t interval, amxc_ts_t* time_ref) {
    int rv = -1;
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id argument (%p) cannot be null or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find ID (%s). Has it been registered already?", id);
    file->interval = interval;
    if(time_ref != NULL) {
        memcpy(&file->time_ref, time_ref, sizeof(*time_ref));
    }
    rv = 0;
exit:
    return rv;
}

int periodicfileupload_start(const char* id) {
    int rv = -1;
    pfu_file_t* file = NULL;
    amxc_var_t profile_dm;

    amxc_var_init(&profile_dm);
    when_str_empty_trace(id, exit, ERROR, "id argument (%p) cannot be null or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find ID (%s). Has it been registered already?", id);
    when_not_null_trace(file->upload_timer, exit, ERROR, "id (%s) is already started", id);
    get_profile_dm(file, &profile_dm);
    when_false_trace(file->status == pfu_profile_status_ok, exit, WARNING, "Skip this profile %s (%d)", file->profile_path, file->status);
    if(file->interval != 0) {
        amxp_timer_new(&file->upload_timer, pfu_upload_timer_cb, file);
        amxp_timer_start(file->upload_timer, pfu_time_to_next_interval(file) * 1000);
        pfu_transfer_cb(file, pfu_state_idle, 0);
    } else {
        pfu_upload_timer_cb(NULL, file);
    }
    rv = 0;
exit:
    amxc_var_clean(&profile_dm);
    return rv;
}

int periodicfileupload_stop(const char* id) {
    int rv = -1;
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    when_null_trace(file->upload_timer, exit, ERROR, "Cannot stop this file. The file probably wasn't started");
    amxp_timer_delete(&file->upload_timer);
    rv = 0;
exit:
    return rv;
}

void periodicfileupload_preupload_cb(const char* id, periodicfileupload_cb_t callback, void* priv) {
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    file->preupload_cb = callback;
    file->preupload_data = priv;
exit:
    return;
}

void periodicfileupload_postupload_cb(const char* id, periodicfileupload_cb_t callback, void* priv) {
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    file->postupload_cb = callback;
    file->postupload_data = priv;
exit:
    return;
}

void periodicfileupload_set_transfer_cb(const char* id, periodicfileupload_transfer_cb_t callback, void* priv) {
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    file->transfer_cb = callback;
    file->transfer_data = priv;
exit:
    return;
}

periodicfileupload_cb_status_t periodicfileupload_exec_script_cb(const char* id, void* priv) {
    periodicfileupload_cb_status_t rv = PFU_CB_ERROR;
    pfu_file_t* file = NULL;
    const char* script = (const char*) priv;
    amxc_string_t script_fullpath;
    char* script_realpath = NULL;
    amxp_subproc_t* proc = NULL;
    const char* scripts_directory = NULL;

    amxc_string_init(&script_fullpath, 0);
    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    when_str_empty_trace(script, exit, ERROR, "priv cannot be empty");
    scripts_directory = GET_CHAR(amxo_parser_get_config(_parser, "scripts-directory"), NULL);
    amxc_string_setf(&script_fullpath, "%s/%s", scripts_directory, script);
    script_realpath = realpath(amxc_string_get(&script_fullpath, 0), NULL);
    when_str_empty_trace(script_realpath, exit, ERROR, "Couldn't find realpath for %s (%s)", amxc_string_get(&script_fullpath, 0), strerror(errno));
    when_false_trace(strncmp(scripts_directory, script_realpath, strlen(scripts_directory)) == 0, exit, ERROR, "Trying to escape script directory: %s", script_realpath);
    amxp_subproc_new(&proc);
    amxp_subproc_start_wait(proc, 5000, script_realpath, NULL);
    rv = (amxp_subproc_get_exitstatus(proc) == 0) ? PFU_CB_OK : PFU_CB_ERROR;
    if(rv != 0) {
        SAH_TRACEZ_ERROR(ME, "Process %s ended with status %d", script_realpath, rv);
    }
    amxp_subproc_delete(&proc);
exit:
    amxc_string_clean(&script_fullpath);
    free(script_realpath);
    return rv;
}

int periodicfileupload_perform_delayed_transfer(const char* id) {
    int rv = -1;
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    pfu_do_request(file);
    rv = 0;
exit:
    return rv;
}