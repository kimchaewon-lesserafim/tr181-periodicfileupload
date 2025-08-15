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
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <stdio.h>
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
#include <zlib.h>
#include <libgen.h>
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
    if(ftx_request_get_error_code(req) == ftx_error_code_no_error) {
        state = pfu_state_success;
        amxp_timer_delete(&file->http_retry_timer);
        if(!str_empty(amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN))) {
            unlink(amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
            amxc_string_delete(&file->compressed_name);
        }
    } else {
        if(file->http_retry_timer != NULL) {
            amxp_timer_start(file->http_retry_timer, file->http_retry_wait_time * file->http_retry_time_multiplier);
            if(file->http_nb_retry < HTTP_RETRY_MAX_NB_INCR) {
                ++file->http_nb_retry;
                file->http_retry_wait_time *= HTTP_RETRY_WAIT_TIME_MULTIPLIER;
            }
        } else if(!str_empty(amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN))) {
            unlink(amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
            amxc_string_delete(&file->compressed_name);
        }
        SAH_TRACEZ_WARNING(ME, "HTTP request ended with: %d (%s)", ftx_request_get_error_code(req), ftx_request_get_error_reason(req));
    }
exit:
    if((ftx_request_get_error_code(req) == ftx_error_code_no_error) || (file->http_retry_timer == NULL)) {
        pfu_post_transfer(file, state, ftx_request_get_error_code(req));
    }
    ftx_request_delete(&req);
    return true;
}

static int pfu_http_request_https(ftx_request_t* req, amxc_var_t* http_dm) {
    int rv = 0;
    amxc_var_t dm;
    amxc_string_t cabundle_dotted_path;
    amxc_string_t certificate_dotted_path;

    amxb_bus_ctx_t* ctx = get_periodicfileupload_bus();

    amxc_string_init(&cabundle_dotted_path, 0);
    amxc_string_init(&certificate_dotted_path, 0);
    amxc_var_init(&dm);
    if(!str_empty(GET_CHAR(http_dm, "CABundle"))) {
        amxc_string_setf(&cabundle_dotted_path, "%s.", GET_CHAR(http_dm, "CABundle"));
        rv = amxb_get(ctx, amxc_string_get(&cabundle_dotted_path, 0), 0, &dm, AMXB_GET_TIMEOUT);
        when_failed_trace(rv, exit, ERROR, "Couldn't get CABundle information for %s (%d)", GET_CHAR(http_dm, "CABundle"), rv);
        ftx_request_set_ca_certificates(req, GETP_CHAR(&dm, "0.0.Certificates"), GETP_CHAR(&dm, "0.0.CADir"));
    }
    if(!str_empty(GET_CHAR(http_dm, "Certificate"))) {
        amxc_string_setf(&certificate_dotted_path, "%s.", GET_CHAR(http_dm, "Certificate"));
        rv = amxb_get(ctx, amxc_string_get(&certificate_dotted_path, 0), 0, &dm, AMXB_GET_TIMEOUT);
        when_failed_trace(rv, exit, ERROR, "Couldn't get Certificate information for %s (%d)", GET_CHAR(http_dm, "Certificate"), rv);
        ftx_request_set_client_certificates(req, NULL, GETP_CHAR(&dm, "0.0.ClientCertificate"), GET_CHAR(&dm, "0.0.PrivateKey"));
    }
exit:
    amxc_string_clean(&cabundle_dotted_path);
    amxc_string_clean(&certificate_dotted_path);
    amxc_var_clean(&dm);
    return rv;
}

static int pfu_http_request_add_custom_header_ref(ftx_request_t* req, const char* name, const char* reference) {
    amxc_var_t ret;
    const amxc_htable_t* htable = NULL;
    char* value = NULL;
    int rv = -1;

    amxc_var_init(&ret);
    when_failed_trace(amxb_get(get_periodicfileupload_bus(), reference, AMXB_GET_DEPTH, &ret, AMXB_GET_TIMEOUT), exit, ERROR, "Couldn't amxb_get ref %s", reference);
    htable = amxc_var_constcast(amxc_htable_t, GETP_ARG(&ret, "0.0."));
    when_true_trace((htable == NULL) || (amxc_htable_get_first(htable) == NULL) || (amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit) == NULL), exit, ERROR, "Couldn't get the variable value: %s", reference);
    value = amxc_var_dyncast(cstring_t, amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit));
    when_str_empty_trace(value, exit, ERROR, "Value can't be empty for name %s -> %s", name, reference);
    rv = ftx_request_set_http_header(req, name, value);
exit:
    free(value);
    amxc_var_clean(&ret);
    return rv;
}

static int pfu_http_request_add_custom_headers(ftx_request_t* req, pfu_file_t* file, amxc_var_t* dm) {
    int rv = -1;
    amxc_string_t expected_path;

    amxc_string_init(&expected_path, 0);
    amxc_string_setf(&expected_path, "%s.HTTP.RequestHeaderParameter.", file->profile_path);
    amxc_var_for_each(obj, GETP_ARG(dm, "0.")) {
        if(strcmp(amxc_var_key(obj), amxc_string_get(&expected_path, AMXC_STRING_BEGIN)) == 0) { // Case for template object
            continue;
        }
        if(strncmp(amxc_var_key(obj), amxc_string_get(&expected_path, AMXC_STRING_BEGIN), amxc_string_text_length(&expected_path)) == 0) {
            when_str_empty_trace(GET_CHAR(obj, "Name"), exit, ERROR, "custom header Name parameter shouldn't empty");
            if(!str_empty(GET_CHAR(obj, "Value"))) {
                ftx_request_set_http_header(req, GET_CHAR(obj, "Name"), GET_CHAR(obj, "Value"));
            } else if(!str_empty(GET_CHAR(obj, "Reference"))) {
                when_failed(pfu_http_request_add_custom_header_ref(req, GET_CHAR(obj, "Name"), GET_CHAR(obj, "Reference")), exit);
            }
        }
    }
    rv = 0;
exit:
    amxc_string_clean(&expected_path);
    return rv;
}

static int pfu_http_forge_request_url_reference(amxc_string_t* url, const char* name, const char* reference, uint32_t nb_param) {
    amxc_var_t ret;
    const amxc_htable_t* htable = NULL;
    char* value = NULL;
    int rv = -1;

    amxc_var_init(&ret);
    when_failed_trace(amxb_get(get_periodicfileupload_bus(), reference, AMXB_GET_DEPTH, &ret, AMXB_GET_TIMEOUT), exit, ERROR, "Couldn't amxb_get ref %s", reference);
    htable = amxc_var_constcast(amxc_htable_t, GETP_ARG(&ret, "0.0."));
    when_true_trace((htable == NULL) || (amxc_htable_get_first(htable) == NULL) || (amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit) == NULL), exit, ERROR, "Couldn't get the variable value: %s", reference);
    value = amxc_var_dyncast(cstring_t, amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit));
    when_str_empty_trace(value, exit, ERROR, "Value can't be empty for name %s -> %s", name, reference);
    if(nb_param == 0) {
        amxc_string_appendf(url, "?%s=%s", name, value);
    } else {
        amxc_string_appendf(url, "&%s=%s", name, value);
    }
    rv = 0;
exit:
    free(value);
    amxc_var_clean(&ret);
    return rv;
}

static int pfu_http_forge_request_url(pfu_file_t* file, amxc_var_t* dm, amxc_string_t* url) {
    int rv = -1;
    amxc_var_t* http_dm = amxc_var_get_pathf(dm, AMXC_VAR_FLAG_DEFAULT, "0.'%s.HTTP.'.", file->profile_path);
    amxc_string_t expected_path;
    uint32_t nb_param = 0;

    amxc_string_init(&expected_path, 0);
    when_null_trace(http_dm, exit, ERROR, "HTTP dm couldn't be found");
    when_str_empty_trace(GET_CHAR(http_dm, "URL"), exit, ERROR, "Profile %s has empty URL.", file->profile_path);
    when_str_empty_trace(basename(file->file_url), exit, ERROR, "Profile %s has no filename.", file->file_url);
    amxc_string_setf(url, "%s/%s", GET_CHAR(http_dm, "URL"), basename(file->file_url));
    amxc_string_setf(&expected_path, "%s.HTTP.RequestURIParameter.", file->profile_path);
    amxc_var_for_each(obj, GETP_ARG(dm, "0.")) {
        if(strcmp(amxc_var_key(obj), amxc_string_get(&expected_path, AMXC_STRING_BEGIN)) == 0) {         // Case for template object
            continue;
        }
        if(strncmp(amxc_var_key(obj), amxc_string_get(&expected_path, AMXC_STRING_BEGIN), amxc_string_text_length(&expected_path)) == 0) {
            when_str_empty_trace(GET_CHAR(obj, "Name"), exit, ERROR, "custom URI Name parameter shouldn't empty");
            if(!str_empty(GET_CHAR(obj, "Reference"))) {
                when_failed(pfu_http_forge_request_url_reference(url, GET_CHAR(obj, "Name"), GET_CHAR(obj, "Reference"), nb_param), exit);
            } else {
                SAH_TRACEZ_ERROR(ME, "Value and Reference for %s can't be empty at the same time", GET_CHAR(obj, "Name"));
                goto exit;
            }
            ++nb_param;
        }
    }
    rv = 0;
exit:
    amxc_string_clean(&expected_path);
    return rv;
}

static void pfu_http_request_init_retry(pfu_file_t* file, amxc_var_t* http_dm) {
    when_false(GET_BOOL(http_dm, "RetryEnable"), exit);
    when_true_trace(file->http_retry_timer != NULL, exit, ERROR, "Stop initiating retry, http_retry_timer already initialized");
    file->http_retry_wait_time = GET_UINT32(http_dm, "RetryMinimumWaitInterval");
    file->http_retry_time_multiplier = GET_UINT32(http_dm, "RetryIntervalMultiplier");
    file->http_nb_retry = 0;
    amxp_timer_new(&file->http_retry_timer, pfu_http_retry_request, file);
exit:
    return;
}

static int pfu_http_do_compress(ftx_request_t* req, pfu_file_t* file) {
    int fd_in = -1;
    int fd_out = -1;
    int rv = -1;
    struct stat st = {0};
    void* mapped_file = NULL;
    void* compressed_buffer = NULL;
    uLongf compressed_len = 0;

    amxc_string_new(&file->compressed_name, 0);
    amxc_string_setf(file->compressed_name, "%s/%s.Z", COMPRESSION_TMP_FOLDER, basename(file->file_url));
    fd_in = open(file->file_url, O_RDONLY);
    when_false_trace(fd_in != -1, exit, ERROR, "Couldn't open file %s", file->file_url);
    fd_out = open(amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN), O_CREAT | O_RDWR | O_TRUNC, 0644);
    when_false_trace(fd_out != -1, exit, ERROR, "Couldn't open new file %s", amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
    when_failed_trace(stat(file->file_url, &st), exit, ERROR, "Couldn't stat %s", file->file_url);
    compressed_len = compressBound(st.st_size);
    when_false_trace((mapped_file = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, fd_in, 0)) != MAP_FAILED, exit, ERROR, "Couldn't map the file %s", file->file_url);
    when_null_trace((compressed_buffer = malloc(compressed_len)), exit, ERROR, "Couldn't allocate space for new file of size %lu", compressed_len);
    when_false_trace(compress((Bytef*) compressed_buffer, &compressed_len, mapped_file, st.st_size) == Z_OK, exit, ERROR, "Error while compress()");
    when_false_trace(write(fd_out, compressed_buffer, compressed_len) == (ssize_t) compressed_len, exit, ERROR, "Error while writing the compressed file");
    rv = ftx_request_set_target_file(req, amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
exit:
    if(rv != 0) {
        unlink(amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
        amxc_string_delete(&file->compressed_name);
    }
    free(compressed_buffer);
    munmap(mapped_file, st.st_size);
    close(fd_in);
    close(fd_out);
    return rv;
}

static int pfu_http_do_deflate(ftx_request_t* req, pfu_file_t* file) {
    int fd_in = -1;
    int fd_out = -1;
    int rv = -1;
    struct stat st = {0};
    void* mapped_file = NULL;
    void* compressed_buffer = NULL;
    uLongf compressed_len;
    z_stream ctx = {0};

    amxc_string_new(&file->compressed_name, 0);
    amxc_string_setf(file->compressed_name, "%s/%s.z", COMPRESSION_TMP_FOLDER, basename(file->file_url));
    fd_in = open(file->file_url, O_RDONLY);
    when_false_trace(fd_in != -1, exit, ERROR, "Couldn't open file %s", file->file_url);
    fd_out = open(amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN), O_CREAT | O_RDWR | O_TRUNC, 0644);
    when_false_trace(fd_out != -1, exit, ERROR, "Couldn't open new file %s", amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
    when_failed_trace(stat(file->file_url, &st), exit, ERROR, "Couldn't stat %s", file->file_url);
    compressed_len = compressBound(st.st_size);
    when_false_trace((mapped_file = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, fd_in, 0)) != MAP_FAILED, exit, ERROR, "Couldn't map the file %s", file->file_url);
    when_null_trace((compressed_buffer = calloc(compressed_len + 1, sizeof(uint8_t))), exit, ERROR, "Couldn't allocate space for new file of size %lu", compressed_len);
    deflateInit(&ctx, Z_DEFAULT_COMPRESSION);
    ctx.next_in = mapped_file;
    ctx.avail_in = st.st_size;
    ctx.next_out = compressed_buffer;
    ctx.avail_out = compressed_len;
    rv = deflate(&ctx, Z_FINISH);
    deflateEnd(&ctx);
    when_false_trace(rv == Z_STREAM_END || rv == Z_OK, exit, ERROR, "Error while deflate(): %d", rv);
    when_false_trace(write(fd_out, compressed_buffer, compressed_len) == (ssize_t) compressed_len, exit, ERROR, "Error while writing the compressed file");
    rv = ftx_request_set_target_file(req, amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
exit:
    if(rv != 0) {
        unlink(amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
        amxc_string_delete(&file->compressed_name);
    }
    free(compressed_buffer);
    munmap(mapped_file, st.st_size);
    close(fd_in);
    close(fd_out);
    return rv;
}

static int pfu_http_do_gzip(ftx_request_t* req, pfu_file_t* file) {
    int fd_in = -1;
    gzFile fd_out = NULL;
    int rv = -1;
    struct stat st = {0};
    void* mapped_file = NULL;

    amxc_string_new(&file->compressed_name, 0);
    amxc_string_setf(file->compressed_name, "%s/%s.gzip", COMPRESSION_TMP_FOLDER, basename(file->file_url));
    fd_out = gzopen(amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN), "wb");
    when_null_trace(fd_out, exit, ERROR, "Couldn't open new file %s", amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
    fd_in = open(file->file_url, O_RDONLY);
    when_false_trace(fd_in != -1, exit, ERROR, "Couldn't open file %s", file->file_url);
    when_failed_trace(stat(file->file_url, &st), exit, ERROR, "Couldn't stat file %s", file->file_url);
    when_false_trace((mapped_file = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, fd_in, 0)) != MAP_FAILED, exit, ERROR, "Couldn't map the file %s", file->file_url);
    when_false_trace(gzwrite(fd_out, mapped_file, st.st_size) == st.st_size, exit, ERROR, "Error while writing the compressed file");
    rv = ftx_request_set_target_file(req, amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
exit:
    if(rv != 0) {
        unlink(amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
        amxc_string_delete(&file->compressed_name);
    }
    munmap(mapped_file, st.st_size);
    close(fd_in);
    gzclose(fd_out);
    return rv;
}

static int pfu_http_compress(ftx_request_t* req, pfu_file_t* file, amxc_var_t* http_dm, bool is_retrying) {
    int rv = -1;
    struct {int (* fn)(ftx_request_t*, pfu_file_t*); const char* mnemo; const char* http;} compress_fn[] = {
        {pfu_http_do_compress, "Compress", "compress"},
        {pfu_http_do_deflate, "Deflate", "deflate"},
        {pfu_http_do_gzip, "GZIP", "gzip"},
    };

    if(is_retrying && !str_empty(amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN))) {
        ftx_request_set_target_file(req, amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
    }
    when_true_status(is_retrying, exit, rv = 0);
    when_true_status(strcmp("None", GET_CHAR(http_dm, "Compression")) == 0, exit, rv = 0);
    when_not_null_trace(file->compressed_name, exit, ERROR, "Compression is requested while compressed_name is already set (%s)", amxc_string_get(file->compressed_name, AMXC_STRING_BEGIN));
    for(uint32_t i = 0; i < STRUCT_ARRAY_SIZE(compress_fn); ++i) {
        if(strcmp(compress_fn[i].mnemo, GET_CHAR(http_dm, "Compression")) == 0) {
            when_failed(ftx_request_set_http_header(req, "Content-Encoding", compress_fn[i].http), exit);
            rv = compress_fn[i].fn(req, file);
            break;
        }
    }
exit:
    return rv;
}

void pfu_http_request(pfu_file_t* file, amxc_var_t* dm, bool is_retrying) {
    amxc_var_t* http_dm = amxc_var_get_pathf(dm, AMXC_VAR_FLAG_DEFAULT, "0.'%s.HTTP.'.", file->profile_path);
    amxc_var_t* profile_dm = amxc_var_get_pathf(dm, AMXC_VAR_FLAG_DEFAULT, "0.'%s.'.", file->profile_path);
    ftx_request_t* req = NULL;
    amxc_string_t url;

    amxc_string_init(&url, 0);
    when_false_trace(GET_BOOL(profile_dm, "Enable"), error, WARNING, "Profile is disabled. Not uploading file %s", file->file_url);
    when_failed_trace(ftx_request_new(&req, ftx_request_type_upload, pfu_http_response), error, ERROR, "Couldn't create new HTTP request (libfiletransfer)");
    when_failed(ftx_request_set_data(req, file), error);
    when_failed_trace(access(file->file_url, F_OK), error, ERROR, "The file to be uploaded doesn't exist %s", file->file_url);
    when_failed(ftx_request_set_target_file(req, file->file_url), error);
    when_failed_trace(pfu_http_forge_request_url(file, dm, &url), error, ERROR, "Error while trying to forge URL for file: %s", file->id);
    when_failed(ftx_request_set_url(req, amxc_string_get(&url, AMXC_STRING_BEGIN)), error);
    if(strcmp(GET_CHAR(http_dm, "Method"), "POST") == 0) {
        when_failed(ftx_request_set_upload_method(req, ftx_upload_method_post), error);
    } else if(strcmp(GET_CHAR(http_dm, "Method"), "PUT") == 0) {
        when_failed(ftx_request_set_upload_method(req, ftx_upload_method_put), error);
    } else {
        SAH_TRACEZ_WARNING(ME, "Unknown method, using libfiletransfer default one");
    }
    if(!str_empty(GET_CHAR(http_dm, "Username"))) {
        // Not sure if any authentication works
        when_failed(ftx_request_set_credentials(req, ftx_authentication_any, GET_CHAR(http_dm, "Username"), GET_CHAR(http_dm, "Password")), error);
    }
    if(strcmp(GET_CHAR(profile_dm, "Protocol"), "HTTPS") == 0) {
        when_failed(pfu_http_request_https(req, http_dm), error);
    }
    if(!is_retrying) {
        pfu_http_request_init_retry(file, http_dm);
    }
    when_failed_trace(pfu_http_compress(req, file, http_dm, is_retrying), error, ERROR, "Error while compressing file");
    when_failed(pfu_http_request_add_custom_headers(req, file, dm), error);
    when_failed(ftx_request_set_preferred_ipversion(req, GET_INT32(http_dm, "IPVersion")), error);
    when_failed_trace(ftx_request_send(req), error, ERROR, "Failed to send the request");
    amxc_string_clean(&url);
    return;
error:
    amxc_string_clean(&url);
    ftx_request_delete(&req);
    pfu_post_transfer(file, pfu_state_error, ftx_error_code_invalid_arguments);
}
