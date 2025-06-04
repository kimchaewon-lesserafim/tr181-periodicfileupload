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

static void pfu_http_retry_request(UNUSED amxp_timer_t* timer, void* priv) {
    pfu_file_t* file = (pfu_file_t*) priv;

    SAH_TRACEZ_NOTICE(ME, "Retry for file %s", file->id);
    pfu_do_request(file, true);
}

static bool pfu_http_response(ftx_request_t* req, void* priv) {
    pfu_file_t* file = (pfu_file_t*) priv;
    periodicfileupload_state_t state = pfu_state_error;

    when_null(file, exit);
    if(ftx_request_get_error_code(req) == 0) {
        state = pfu_state_success;
        amxp_timer_delete(&file->http_retry_timer);
    } else {
        if(file->http_retry_timer != NULL) {
            amxp_timer_start(file->http_retry_timer, file->http_retry_wait_time * file->http_retry_time_multiplier);
            if(file->http_nb_retry < 10) {
                ++file->http_nb_retry;
                file->http_retry_wait_time *= 2;
            }
        }
        SAH_TRACEZ_WARNING(ME, "HTTP request ended with: %d (%s)", ftx_request_get_error_code(req), ftx_request_get_error_reason(req));
    }
exit:
    if((ftx_request_get_error_code(req) == 0) || (file->http_retry_timer == NULL)) {
        pfu_post_transfer(file, state, ftx_request_get_error_code(req));
    }
    ftx_request_delete(&req);
    return true;
}

static const char* get_amxc_ts_format_string(amxc_ts_t* time) {
    static char format[256] = {0};
    struct tm tm = {0};

    format[0] = '\0';
    when_null(time, exit);
    amxc_ts_to_tm_utc(time, &tm);
    sprintf(format, "%04d-%02d-%02d_%02d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
exit:
    return format;
}

static void pfu_http_request_https(ftx_request_t* req, amxc_var_t* http_dm) {
    int rv = 0;
    amxc_var_t dm;

    amxc_var_init(&dm);
    if(!str_empty(GET_CHAR(http_dm, "CABundle"))) {
        rv = amxb_get(get_periodicfileupload_bus(), GET_CHAR(http_dm, "CABundle"), 0, &dm, 1);
        if(rv == amxd_status_ok) {
            ftx_request_set_ca_certificates(req, GETP_CHAR(&dm, "0.0.Certificates"), GETP_CHAR(&dm, "0.0.CADir"));
        } else {
            SAH_TRACEZ_ERROR(ME, "Couldn't get CABundle information for %s (%d)", GET_CHAR(http_dm, "CABundle"), rv);
        }
    }
    if(!str_empty(GET_CHAR(http_dm, "Certificate"))) {
        rv = amxb_get(get_periodicfileupload_bus(), GET_CHAR(http_dm, "Certificate"), 0, &dm, 1);
        if(rv == amxd_status_ok) {
            ftx_request_set_client_certificates(req, NULL, GETP_CHAR(&dm, "0.0.ClientCertificate"), GET_CHAR(&dm, "0.0.PrivateKey"));
        } else {
            SAH_TRACEZ_ERROR(ME, "Couldn't get Certificate information for %s (%d)", GET_CHAR(http_dm, "Certificate"), rv);
        }

    }
    amxc_var_clean(&dm);
}

static void pfu_http_request_add_custom_headers(ftx_request_t* req, pfu_file_t* file, amxc_var_t* dm) {
    amxc_string_t expected_path;

    amxc_string_init(&expected_path, 0);
    amxc_string_setf(&expected_path, "%s.HTTP.RequestHeaderParameter.", file->profile_path);
    amxc_var_for_each(obj, GETP_ARG(dm, "0.")) {
        if(strcmp(amxc_var_key(obj), amxc_string_get(&expected_path, 0)) == 0) { // Case for template object
            continue;
        }
        if(strncmp(amxc_var_key(obj), amxc_string_get(&expected_path, 0), amxc_string_text_length(&expected_path)) == 0) {
            if(str_empty(GET_CHAR(obj, "Name"))) {
                continue;
            }
            if(!str_empty(GET_CHAR(obj, "Value"))) {
                ftx_request_set_http_header(req, GET_CHAR(obj, "Name"), GET_CHAR(obj, "Value"));
            } else if(!str_empty(GET_CHAR(obj, "Reference"))) {
                amxc_var_t ret;
                int rv;

                amxc_var_init(&ret);
                rv = amxb_get(get_periodicfileupload_bus(), GET_CHAR(obj, "Reference"), 10, &ret, 1);
                const amxc_htable_t* htable = amxc_var_constcast(amxc_htable_t, GETP_ARG(&ret, "0.0."));
                if((htable == NULL) || (amxc_htable_get_first(htable) == NULL) || (amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit) == NULL)) {
                    SAH_TRACEZ_ERROR(ME, "Couldn't get the variable value: %s (%d)", GET_CHAR(obj, "Reference"), rv);
                    amxc_var_clean(&ret);
                    continue;
                }
                char* value = amxc_var_dyncast(cstring_t, amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit));
                if(!str_empty(value)) {
                    ftx_request_set_http_header(req, GET_CHAR(obj, "Name"), value);
                }
                free(value);
                amxc_var_clean(&ret);
            }
        }
    }
    amxc_string_clean(&expected_path);
    return;
}

static int pfu_http_forge_request_url(pfu_file_t* file, amxc_var_t* dm, amxc_string_t* url) {
    int rv = -1;
    amxc_ts_t now;
    amxc_var_t* http_dm = amxc_var_get_pathf(dm, AMXC_VAR_FLAG_DEFAULT, "0.'%s.HTTP.'.", file->profile_path);
    amxc_string_t expected_path;
    uint32_t nb_param = 0;

    amxc_string_init(&expected_path, 0);
    when_null_trace(http_dm, exit, ERROR, "HTTP dm couldn't be found");
    when_str_empty_trace(GET_CHAR(http_dm, "URL"), exit, ERROR, "Profile %s has empty URL.", file->profile_path);
    amxc_ts_now(&now);
    amxc_string_setf(url, "%s/%s_%s", GET_CHAR(http_dm, "URL"), get_amxc_ts_format_string(&now), basename(file->file_url));
    amxc_string_setf(&expected_path, "%s.HTTP.RequestURIParameter.", file->profile_path);
    amxc_var_for_each(obj, GETP_ARG(dm, "0.")) {
        if(strcmp(amxc_var_key(obj), amxc_string_get(&expected_path, 0)) == 0) {         // Case for template object
            continue;
        }
        if(strncmp(amxc_var_key(obj), amxc_string_get(&expected_path, 0), amxc_string_text_length(&expected_path)) == 0) {
            if(str_empty(GET_CHAR(obj, "Name"))) {
                continue;
            }
            if(!str_empty(GET_CHAR(obj, "Value"))) {
                if(nb_param == 0) {
                    amxc_string_appendf(url, "?%s=%s", GET_CHAR(obj, "Name"), GET_CHAR(obj, "Value"));
                } else {
                    amxc_string_appendf(url, "&%s=%s", GET_CHAR(obj, "Name"), GET_CHAR(obj, "Value"));
                }
                ++nb_param;
            } else if(!str_empty(GET_CHAR(obj, "Reference"))) {
                amxc_var_t ret;
                int get_rv;

                amxc_var_init(&ret);
                get_rv = amxb_get(get_periodicfileupload_bus(), GET_CHAR(obj, "Reference"), 10, &ret, 1);
                const amxc_htable_t* htable = amxc_var_constcast(amxc_htable_t, GETP_ARG(&ret, "0.0."));
                if((htable == NULL) || (amxc_htable_get_first(htable) == NULL) || (amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit) == NULL)) {
                    SAH_TRACEZ_ERROR(ME, "Couldn't get the variable value: %s (%d)", GET_CHAR(obj, "Reference"), get_rv);
                    amxc_var_clean(&ret);
                    continue;
                }
                char* value = amxc_var_dyncast(cstring_t, amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit));
                if(!str_empty(value)) {
                    if(nb_param == 0) {
                        amxc_string_appendf(url, "?%s=%s", GET_CHAR(obj, "Name"), value);
                    } else {
                        amxc_string_appendf(url, "&%s=%s", GET_CHAR(obj, "Name"), value);
                    }
                    ++nb_param;
                }
                free(value);
                amxc_var_clean(&ret);
            }
        }
    }
    rv = 0;
exit:
    amxc_string_clean(&expected_path);
    return rv;
}

static void pfu_http_request_init_retry(pfu_file_t* file, amxc_var_t* http_dm) {
    when_false(GET_BOOL(http_dm, "RetryEnable"), exit);
    file->http_retry_wait_time = GET_UINT32(http_dm, "RetryMinimumWaitInterval");
    file->http_retry_time_multiplier = GET_UINT32(http_dm, "RetryIntervalMultiplier");
    file->http_nb_retry = 0;
    amxp_timer_new(&file->http_retry_timer, pfu_http_retry_request, file);
exit:
    return;
}

void pfu_http_request(pfu_file_t* file, amxc_var_t* dm, bool is_retrying) {
    amxc_var_t* http_dm = amxc_var_get_pathf(dm, AMXC_VAR_FLAG_DEFAULT, "0.'%s.HTTP.'.", file->profile_path);
    amxc_var_t* profile_dm = amxc_var_get_pathf(dm, AMXC_VAR_FLAG_DEFAULT, "0.'%s.'.", file->profile_path);
    ftx_request_t* req = NULL;
    amxc_string_t url;

    amxc_string_init(&url, 0);
    when_false_trace(GET_BOOL(profile_dm, "Enable"), error, WARNING, "Profile is disabled. Not uploading file %s", file->file_url);
    when_failed_trace(ftx_request_new(&req, ftx_request_type_upload, pfu_http_response), error, ERROR, "Couldn't create new HTTP request (libfiletransfer)");
    ftx_request_set_data(req, file);
    when_failed_trace(access(file->file_url, F_OK), error, ERROR, "The file to be uploaded doesn't exist %s", file->file_url);
    when_failed_trace(pfu_http_forge_request_url(file, dm, &url), error, ERROR, "Error while trying to forge URL for file: %s", file->id);
    ftx_request_set_url(req, amxc_string_get(&url, 0));
    if(strcmp(GET_CHAR(http_dm, "Method"), "POST") == 0) {
        ftx_request_set_upload_method(req, ftx_upload_method_post);
    } else if(strcmp(GET_CHAR(http_dm, "Method"), "PUT") == 0) {
        ftx_request_set_upload_method(req, ftx_upload_method_put);
    }
    if(!str_empty(GET_CHAR(http_dm, "Username"))) {
        // Not sure if any authentication works
        ftx_request_set_credentials(req, ftx_authentication_any, GET_CHAR(http_dm, "Username"), GET_CHAR(http_dm, "Password"));
    }
    if(strcmp(GET_CHAR(profile_dm, "Protocol"), "HTTPS") == 0) {
        pfu_http_request_https(req, http_dm);
    }
    if(!is_retrying) {
        pfu_http_request_init_retry(file, http_dm);
    }
    pfu_http_request_add_custom_headers(req, file, dm);
    ftx_request_set_preferred_ipversion(req, GET_INT32(http_dm, "IPVersion"));
    ftx_request_set_target_file(req, file->file_url);
    when_failed_trace(ftx_request_send(req), error, ERROR, "Failed to send the request");
    amxc_string_clean(&url);
    return;
error:
    amxc_string_clean(&url);
    ftx_request_delete(&req);
    pfu_post_transfer(file, pfu_state_error, ftx_error_code_invalid_arguments);
}
