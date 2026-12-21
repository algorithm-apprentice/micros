#ifndef MICROS_SEF_H
#define MICROS_SEF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/pm.h"

/*
 * System Event Framework (SEF) Live Update client API for dynamic RS-managed
 * services and user-space hardware drivers (ADR-0269).
 */
enum sef_lu_outcome {
    SEF_LU_NONE = 0,
    SEF_LU_COMMITTED = 1,
    SEF_LU_ROLLBACK = 2,
};

bool sef_lu_is_candidate(void);
bool sef_lu_init(void);
bool sef_lu_requested(void);
void sef_lu_clear_request(void);

bool sef_lu_receive_state(
    void *buf,
    size_t buf_cap,
    size_t *len_out,
    uint32_t *ver_out
);

bool sef_lu_handoff(
    const void *state,
    size_t len,
    uint32_t version,
    enum sef_lu_outcome *outcome_out
);

bool sef_lu_refuse(uint32_t reason);

bool sef_lu_commit(bool ok, uint32_t fail_code);

#endif
