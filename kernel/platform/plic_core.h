#ifndef KERNEL_PLIC_CORE_H
#define KERNEL_PLIC_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/tty.h"

enum {
    PLIC_SOURCE_MAX = 31,
    PLIC_MAX_SOURCES = 255,
    PLIC_ENABLE_WORDS = 8,
    PLIC_MAX_CONTEXTS = 16,
    PLIC_CONTEXT_NONE = 0xffU,
};

enum plic_error {
    PLIC_OK = 0,
    PLIC_ERROR_ARGUMENT,
    PLIC_ERROR_STATE,
    PLIC_ERROR_INVARIANT,
};

enum micros_plic_phase {
    PLIC_UNINITIALIZED = 0,
    PLIC_DISABLED,
    PLIC_PREPARED,
    PLIC_ENABLED,
};

struct plic_context_registers {
    uint64_t hart_id;
    uint32_t context_id;
    uint32_t reserved;
    volatile uint32_t *enable;
    volatile uint32_t *threshold;
    volatile uint32_t *claim_complete;
};

struct plic_registers {
    volatile uint32_t *priority;
    volatile uint32_t *priority_base;
    volatile uint32_t *enable;
    volatile uint32_t *threshold;
    volatile uint32_t *claim_complete;
    uint32_t tty_source;
    uint32_t source_count;
    uint32_t context_count;
    uint32_t boot_context_id;
    uint64_t boot_hart_id;
    const struct plic_context_registers *contexts;
};

struct micros_plic_controller {
    uint64_t magic;
    enum micros_plic_phase phase;
    uint32_t tty_source;
    uint32_t source_count;
    uint32_t enable_word_count;
    uint32_t context_count;
    uint32_t dynamic_priority_mask[PLIC_ENABLE_WORDS];
    uint32_t dynamic_enabled_mask[PLIC_ENABLE_WORDS];
    uint32_t context_enabled_mask[PLIC_MAX_CONTEXTS][PLIC_ENABLE_WORDS];
    uint8_t source_target_context[PLIC_MAX_SOURCES + 1U];
    uint8_t source_claimed_context[PLIC_MAX_SOURCES + 1U];
    uint64_t context_claimed_count[PLIC_MAX_CONTEXTS];
    struct plic_context_registers contexts[PLIC_MAX_CONTEXTS];
    struct plic_registers registers;
};

struct plic_tty_enable_plan {
    uint64_t validation_magic;
};

enum plic_error plic_controller_initialize(
    struct micros_plic_controller *controller,
    const struct plic_registers *registers
);
enum plic_error plic_controller_validate(
    const struct micros_plic_controller *controller
);
enum plic_error plic_controller_prepare_tty(
    struct micros_plic_controller *controller
);
enum plic_error plic_controller_prepare_tty_enable(
    const struct micros_plic_controller *controller,
    struct plic_tty_enable_plan *plan
);
void plic_controller_commit_tty_prepare_prevalidated(
    struct micros_plic_controller *controller,
    const struct plic_tty_enable_plan *plan
);
void plic_controller_commit_tty_enable_prevalidated(
    struct micros_plic_controller *controller,
    struct plic_tty_enable_plan *plan
);
enum plic_error plic_controller_enable_tty(
    struct micros_plic_controller *controller
);
enum plic_error plic_controller_disable_tty(
    struct micros_plic_controller *controller
);
enum plic_error plic_controller_panic_disable(
    struct micros_plic_controller *controller
);
enum plic_error plic_controller_configure_source(
    struct micros_plic_controller *controller,
    uint32_t source,
    bool enable
);
enum plic_error plic_controller_unconfigure_source(
    struct micros_plic_controller *controller,
    uint32_t source
);
enum plic_error plic_controller_mask_source(
    struct micros_plic_controller *controller,
    uint32_t source
);
enum plic_error plic_controller_unmask_source(
    struct micros_plic_controller *controller,
    uint32_t source
);
bool plic_controller_has_enabled_sources(
    const struct micros_plic_controller *controller
);
bool plic_controller_has_enabled_sources_for_context(
    const struct micros_plic_controller *controller,
    uint32_t context_index
);
bool plic_controller_find_context_by_hart_id(
    const struct micros_plic_controller *controller,
    uint64_t hart_id,
    uint32_t *context_index_out
);
enum plic_error plic_controller_set_source_affinity(
    struct micros_plic_controller *controller,
    uint32_t source,
    uint32_t target_context_index
);
enum plic_error plic_controller_source_target_context(
    const struct micros_plic_controller *controller,
    uint32_t source,
    uint32_t *target_context_index_out
);
enum plic_error plic_controller_claim_on_context(
    struct micros_plic_controller *controller,
    uint32_t context_index,
    uint32_t *source
);
enum plic_error plic_controller_claim(
    struct micros_plic_controller *controller,
    uint32_t *source
);
enum plic_error plic_controller_complete(
    struct micros_plic_controller *controller,
    uint32_t source
);
uint64_t plic_controller_context_claimed_count(
    const struct micros_plic_controller *controller,
    uint32_t context_index
);

#endif
