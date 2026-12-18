/*
 * Copyright 2020-2026 AVSystem <avsystem@avsystem.com>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <persistence.h>

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>

#include <avsystem/commons/avs_defs.h>
#include <avsystem/commons/avs_log.h>
#include <avsystem/commons/avs_stream.h>
#include <avsystem/commons/avs_stream_simple_io.h>

#include <anjay/attr_storage.h>
#include <anjay/core.h>
#include <anjay/security.h>
#include <anjay/server.h>

#include <nvm_partition.h>

#if defined(STM32L496xx) || defined(STM32L462xx)
#include "stm32l4xx_hal.h"
#endif // defined(STM32L496xx) || defined(STM32L462xx)

#if defined(STM32U585xx)
#include "stm32u5xx_hal.h"
#endif // defined(STM32U585xx)

#define LOG(Level, ...) avs_log(persistence, Level, __VA_ARGS__)

static anjay_persistence_open_mode_t current_mode[2];

static inline int make_index(nvm_partition_t partition) {
    return partition == NVM_PARTITION_MODULES_A ? 0 : 1;
}

static anjay_persistence_open_mode_t
get_current_mode(nvm_partition_t partition) {
    return current_mode[make_index(partition)];
}

static void set_current_mode(nvm_partition_t partition,
                             anjay_persistence_open_mode_t mode) {
    current_mode[make_index(partition)] = mode;
}

void persistence_clear(void) {
    int result = nvm_partition_clear(NVM_PARTITION_MODULES_A);
    result |= nvm_partition_clear(NVM_PARTITION_MODULES_B);
    if (result) {
        LOG(ERROR, "Failed to clear modules partitions");
    }
#ifdef ANJAY_WITH_CORE_PERSISTENCE
    persistence_core_clear();
#endif // ANJAY_WITH_CORE_PERSISTENCE
}

#ifdef ANJAY_WITH_CORE_PERSISTENCE
void persistence_core_clear(void) {
    if (nvm_partition_clear(NVM_PARTITION_CORE)) {
        LOG(ERROR, "Failed to clear core partition");
    }
}
#endif // ANJAY_WITH_CORE_PERSISTENCE

avs_error_t persistence_open(void *arg,
                             anjay_persistence_location_t location,
                             anjay_persistence_open_mode_t mode,
                             avs_stream_t **out_stream) {
    assert(mode == ANJAY_PERSISTENCE_OPEN_WRITE_TRUNCATE
           || mode == ANJAY_PERSISTENCE_OPEN_READ);
    assert(location == ANJAY_PERSISTENCE_LOCATION_A
           || location == ANJAY_PERSISTENCE_LOCATION_B);
    (void) arg;

    nvm_partition_t partition = location == ANJAY_PERSISTENCE_LOCATION_A
                                        ? NVM_PARTITION_MODULES_A
                                        : NVM_PARTITION_MODULES_B;

    set_current_mode(partition, mode);

    if ((mode == ANJAY_PERSISTENCE_OPEN_READ
                 ? nvm_partition_stream_input_open(partition, out_stream)
                 : nvm_partition_stream_output_open(partition, out_stream))) {
        LOG(ERROR, "Failed to open partition stream");
        return avs_errno(AVS_EIO);
    }

    if (!*out_stream) {
        assert(mode == ANJAY_PERSISTENCE_OPEN_READ);
        return avs_errno(AVS_ENOENT);
    }

    LOG(INFO, "Successfully open persistence partition");

    return AVS_OK;
}

avs_error_t persistence_close(void *arg, avs_stream_t *stream) {
    assert(stream);

    (void) arg;

    avs_error_t err;

    void *stream_ctx;
    if (avs_is_err(err = avs_stream_simple_get_context(stream, &stream_ctx))) {
        LOG(ERROR, "Failed to get stream context");
        return err;
    }

    nvm_partition_t partition = nvm_partition_partition_from_ctx(stream_ctx);

    if (avs_is_err(err = avs_stream_cleanup(&stream))) {
        LOG(ERROR, "Failed to cleanup partition stream");
        return err;
    }

    if (get_current_mode(partition) == ANJAY_PERSISTENCE_OPEN_WRITE_TRUNCATE
            && nvm_partition_mark_valid(partition)) {
        LOG(ERROR, "Failed to mark the partition valid");
        return avs_errno(AVS_EIO);
    }

    return AVS_OK;
}

void persistence_failure(void *arg) {
    (void) arg;

    LOG(ERROR, "Persistence failure, restarting device");
    HAL_NVIC_SystemReset();
}

#ifdef ANJAY_WITH_CORE_PERSISTENCE
anjay_t *persistence_core_try_anjay_new(const anjay_configuration_t *config,
                                        int *status) {
    assert(config);
    assert(status);

    avs_stream_t *stream;
    anjay_t *anjay = NULL;
    *status = -1;
    LOG(INFO, "Try to create anjay object from core persistence");
    if (nvm_partition_stream_input_open(NVM_PARTITION_CORE, &stream)) {
        LOG(ERROR, "Failed to open partition stream");
    } else if (!stream) {
        LOG(WARNING, "Partition not marked valid");
    } else {
        if (!(anjay = anjay_new_from_core_persistence(config, stream))) {
            LOG(ERROR, "Failed to create anjay object from core persistence");
        }

        if (avs_is_err(avs_stream_cleanup(&stream))) {
            LOG(ERROR, "Failed to cleanup partition stream");
        }

        *status = 0;
    }

    return anjay ? anjay : anjay_new(config);
}

void persistence_core_try_anjay_delete(anjay_t *anjay) {
    avs_stream_t *stream;
    if (nvm_partition_stream_output_open(NVM_PARTITION_CORE, &stream)
            || !stream) {
        LOG(ERROR, "Failed to open partition stream");
        return;
    }

    if (!anjay_delete_with_core_persistence(anjay, stream)) {
        LOG(INFO, "Successfully persisted core state");
    }

    if (avs_is_err(avs_stream_cleanup(&stream))) {
        LOG(ERROR, "Failed to cleanup partition stream");
        return;
    }

    if (nvm_partition_mark_valid(NVM_PARTITION_CORE)) {
        LOG(ERROR, "Failed to mark the partition valid");
        return;
    }
}
#endif // ANJAY_WITH_CORE_PERSISTENCE
