#include "kernel/boot/bootstrap_manifest_internal.h"

#include "micros/platform_info.h"

struct role_profile_ids {
    uint8_t vm_profile_id;
    uint8_t pm_profile_id;
    uint8_t console_profile_id;
};

const struct privilege_profile *bootstrap_manifest_find_profile(
    const struct privilege_profile *profiles,
    size_t count,
    uint8_t profile_id
)
{
    size_t index;

    for (index = 0; index < count; ++index) {
        if (profiles[index].id == profile_id) {
            return &profiles[index];
        }
    }
    return NULL;
}

static bool profile_matches(
    const struct privilege_profile *profile,
    uint8_t id,
    const char *name,
    uint32_t operations,
    uint32_t call_targets,
    uint32_t notify_targets,
    uint64_t kernel_operations
)
{
    return profile != NULL
        && profile->id == id
        && bootstrap_manifest_fixed_name_matches_literal(profile->name, name)
        && profile->operations == operations
        && profile->call_targets == call_targets
        && profile->send_targets == 0
        && profile->notify_targets == notify_targets
        && profile->irq_mask == 0
        && profile->kernel_operations == kernel_operations;
}

static bool profile_matches_optional_targets(
    const struct privilege_profile *profile,
    uint8_t id,
    const char *name,
    uint32_t operations,
    uint32_t base_call_targets,
    uint32_t optional_call_targets,
    uint32_t notify_targets,
    uint64_t kernel_operations
)
{
    return profile != NULL
        && profile->id == id
        && bootstrap_manifest_fixed_name_matches_literal(profile->name, name)
        && profile->operations == operations
        && (profile->call_targets & base_call_targets) == base_call_targets
        && (
            profile->call_targets
            & ~(base_call_targets | optional_call_targets)
        ) == 0
        && profile->send_targets == 0
        && profile->notify_targets == notify_targets
        && profile->irq_mask == 0
        && profile->kernel_operations == kernel_operations;
}

static bool core_service_profiles_match(
    const struct privilege_profile *profiles,
    size_t profile_count,
    bool ds_present,
    bool sched_present,
    bool rs_present,
    bool blk_present,
    bool mfs_present,
    bool mfs_root
)
{
    const uint32_t launcher_target =
        UINT32_C(1)
        << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER;
    const uint32_t bootstrap_service_operations =
        PRIVILEGE_OPERATION_RECEIVE
        | PRIVILEGE_OPERATION_CALL;
    const uint32_t optional_pm = mfs_root
        ? (rs_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_RS) : 0)
        : (
            (ds_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_DS) : 0)
            | (
                sched_present
                    ? (UINT32_C(1) << PRIVILEGE_PROFILE_SCHED)
                    : 0
            )
            | (rs_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_RS) : 0)
            | (blk_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_BLK) : 0)
            | (mfs_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_MFS) : 0)
        );

    return profile_matches(
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER
        ),
        PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        "BOOTSTRAP_LAUNCHER",
        PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_REPLY,
        0,
        0,
        KERNEL_OPERATION_BOOTSTRAP_CONTROL
    )
        && profile_matches_optional_targets(
            bootstrap_manifest_find_profile(
                profiles,
                profile_count,
                PRIVILEGE_PROFILE_VM
            ),
            PRIVILEGE_PROFILE_VM,
            "VM",
             bootstrap_service_operations
                 | PRIVILEGE_OPERATION_REPLY
                 | (mfs_root ? PRIVILEGE_OPERATION_NOTIFY : 0),
             launcher_target,
             (mfs_root && blk_present) ? (UINT32_C(1) << PRIVILEGE_PROFILE_BLK) : 0,
             mfs_root ? (UINT32_C(1) << PRIVILEGE_PROFILE_VFS) : 0,
             KERNEL_OPERATION_VM_HANDOFF | (mfs_root ? KERNEL_OPERATION_VM_FILE : 0)
        )
        && profile_matches_optional_targets(
            bootstrap_manifest_find_profile(
                profiles,
                profile_count,
                PRIVILEGE_PROFILE_PM
            ),
            PRIVILEGE_PROFILE_PM,
            "PM",
            bootstrap_service_operations
                | PRIVILEGE_OPERATION_REPLY
                | PRIVILEGE_OPERATION_REPLY_RECEIVE,
            launcher_target
                | (
                    UINT32_C(1)
                    << PRIVILEGE_PROFILE_VM
                ) | (
                    UINT32_C(1)
                    << PRIVILEGE_PROFILE_VFS
                ),
            optional_pm,
            0,
            KERNEL_OPERATION_PM_CONTROL
        );
}

static bool io_service_profiles_match(
    const struct privilege_profile *profiles,
    size_t profile_count,
    bool ds_present,
    bool sched_present,
    bool rs_present,
    bool blk_present,
    bool mfs_present,
    bool net_present,
    const struct privilege_profile *ramfs,
    bool mfs_root
)
{
    const uint32_t launcher_target =
        UINT32_C(1)
        << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER;
    const uint32_t bootstrap_service_operations =
        PRIVILEGE_OPERATION_RECEIVE
        | PRIVILEGE_OPERATION_CALL;
    const uint32_t optional_ds =
        ds_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_DS) : 0;
    const uint32_t root_target = UINT32_C(1) << (
        mfs_root ? PRIVILEGE_PROFILE_MFS : PRIVILEGE_PROFILE_RAMFS
    );
    const uint32_t optional_vfs = mfs_root
        ? (
            (net_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_NET) : 0)
            | optional_ds
            | (
                sched_present
                    ? (UINT32_C(1) << PRIVILEGE_PROFILE_SCHED)
                    : 0
            )
            | (rs_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_RS) : 0)
        )
        : (
            (UINT32_C(1) << PRIVILEGE_PROFILE_VM)
            | optional_ds
            | (
                sched_present
                    ? (UINT32_C(1) << PRIVILEGE_PROFILE_SCHED)
                    : 0
            )
            | (rs_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_RS) : 0)
            | (blk_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_BLK) : 0)
            | (mfs_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_MFS) : 0)
            | (net_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_NET) : 0)
        );

    const struct privilege_profile *vfs =
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            PRIVILEGE_PROFILE_VFS
        );
    const bool vfs_notifies_pm =
        vfs != NULL && (vfs->operations & PRIVILEGE_OPERATION_NOTIFY) != 0;
    const bool vfs_uses_senda =
        mfs_root && vfs != NULL && (vfs->operations & PRIVILEGE_OPERATION_SENDA) != 0;
    const uint64_t vfs_allowed_ops =
        KERNEL_OPERATION_PLATFORM_CONTROL
        | KERNEL_OPERATION_DEVICE_CONTROL;
    const uint64_t vfs_kernel_ops =
        (vfs != NULL && (vfs->kernel_operations & ~vfs_allowed_ops) == 0)
            ? vfs->kernel_operations
            : 0;
    const uint32_t vfs_base_call = launcher_target
        | (UINT32_C(1) << PRIVILEGE_PROFILE_TTY)
        | root_target
        | (mfs_root ? (UINT32_C(1) << PRIVILEGE_PROFILE_VM) : 0);
    const uint32_t vfs_expected_ops = bootstrap_service_operations
        | PRIVILEGE_OPERATION_REPLY
        | PRIVILEGE_OPERATION_REPLY_RECEIVE
        | (vfs_notifies_pm ? PRIVILEGE_OPERATION_NOTIFY : 0)
        | (vfs_uses_senda ? PRIVILEGE_OPERATION_SENDA : 0);
    const uint32_t vfs_expected_send = vfs_uses_senda
        ? (UINT32_C(1) << PRIVILEGE_PROFILE_MFS) : 0;

    return profile_matches_optional_targets(
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            PRIVILEGE_PROFILE_TTY
        ),
        PRIVILEGE_PROFILE_TTY,
        "TTY",
        bootstrap_service_operations
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_NOTIFY,
        launcher_target,
        optional_ds,
        UINT32_C(1) << PRIVILEGE_PROFILE_VFS,
        KERNEL_OPERATION_TTY_CONTROL
    )
        && (mfs_root || profile_matches_optional_targets(
            ramfs,
            PRIVILEGE_PROFILE_RAMFS,
            "RAMFS",
            bootstrap_service_operations
                | PRIVILEGE_OPERATION_REPLY
                | PRIVILEGE_OPERATION_REPLY_RECEIVE,
            launcher_target,
            optional_ds,
            0,
            0
        ))
        && (
            vfs != NULL
            && vfs->id == PRIVILEGE_PROFILE_VFS
            && bootstrap_manifest_fixed_name_matches_literal(vfs->name, "VFS")
            && vfs->operations == vfs_expected_ops
            && (vfs->call_targets & vfs_base_call) == vfs_base_call
            && (vfs->call_targets & ~(vfs_base_call | optional_vfs)) == 0
            && vfs->send_targets == vfs_expected_send
            && vfs->notify_targets == (vfs_notifies_pm ? (UINT32_C(1) << PRIVILEGE_PROFILE_PM) : 0)
            && vfs->irq_mask == 0
            && vfs->kernel_operations == vfs_kernel_ops
        );
}

static bool application_profile_matches(
    const struct privilege_profile *profiles,
    size_t profile_count,
    bool ds_present,
    bool rs_present
)
{
    const uint32_t optional_app =
        (UINT32_C(1) << PRIVILEGE_PROFILE_VM)
        | (ds_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_DS) : 0)
        | (rs_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_RS) : 0);

    return profile_matches_optional_targets(
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            PRIVILEGE_PROFILE_APPLICATION
        ),
        PRIVILEGE_PROFILE_APPLICATION,
        "APPLICATION",
        PRIVILEGE_OPERATION_CALL,
        (
            UINT32_C(1)
            << PRIVILEGE_PROFILE_PM
        ) | (
            UINT32_C(1)
            << PRIVILEGE_PROFILE_VFS
        ),
        optional_app,
        0,
        0
    );
}

static bool ds_profile_matches(
    const struct privilege_profile *ds
)
{
    const uint32_t launcher_target =
        UINT32_C(1)
        << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER;
    const uint32_t forbidden_notify =
        launcher_target | (UINT32_C(1) << PRIVILEGE_PROFILE_DS);

    if (ds == NULL) {
        return true;
    }
    return ds->id == PRIVILEGE_PROFILE_DS
        && bootstrap_manifest_fixed_name_matches_literal(ds->name, "DS")
        && ds->operations
            == (
                PRIVILEGE_OPERATION_RECEIVE
                | PRIVILEGE_OPERATION_CALL
                | PRIVILEGE_OPERATION_REPLY
                | PRIVILEGE_OPERATION_REPLY_RECEIVE
                | PRIVILEGE_OPERATION_NOTIFY
            )
        && ds->call_targets == launcher_target
        && ds->send_targets == 0
        && ds->notify_targets != 0
        && (ds->notify_targets & forbidden_notify) == 0
        && ds->irq_mask == 0
        && ds->kernel_operations == 0;
}

static bool sched_profile_matches(
    const struct privilege_profile *sched,
    bool ds_present
)
{
    const uint32_t launcher_target =
        UINT32_C(1)
        << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER;
    const uint32_t optional_ds =
        ds_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_DS) : 0;

    if (sched == NULL) {
        return true;
    }
    return profile_matches_optional_targets(
        sched,
        PRIVILEGE_PROFILE_SCHED,
        "SCHED",
        PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE,
        launcher_target,
        optional_ds,
        0,
        KERNEL_OPERATION_SCHED_CONTROL
    );
}

static bool rs_profile_matches(
    const struct privilege_profile *rs,
    bool ds_present,
    bool sched_present
)
{
    const uint32_t launcher_target =
        UINT32_C(1)
        << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER;
    const uint32_t optional_calls =
        (ds_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_DS) : 0)
        | (
            sched_present
                ? (UINT32_C(1) << PRIVILEGE_PROFILE_SCHED)
                : 0
        )
        | (UINT32_C(1) << PRIVILEGE_PROFILE_PM)
        | (UINT32_C(1) << PRIVILEGE_PROFILE_VFS);
    const uint32_t forbidden_notify =
        launcher_target | (UINT32_C(1) << PRIVILEGE_PROFILE_RS);

    const uint32_t rs_base_ops =
        PRIVILEGE_OPERATION_RECEIVE
        | PRIVILEGE_OPERATION_CALL
        | PRIVILEGE_OPERATION_REPLY
        | PRIVILEGE_OPERATION_REPLY_RECEIVE
        | PRIVILEGE_OPERATION_NOTIFY;

    if (rs == NULL) {
        return true;
    }
    return rs->id == PRIVILEGE_PROFILE_RS
        && bootstrap_manifest_fixed_name_matches_literal(rs->name, "RS")
        && (
            rs->operations == rs_base_ops
            || rs->operations
                == (rs_base_ops | PRIVILEGE_OPERATION_IPC_FILTER)
        )
        && (rs->call_targets & launcher_target) == launcher_target
        && (rs->call_targets & ~(launcher_target | optional_calls)) == 0
        && rs->send_targets == 0
        && rs->notify_targets != 0
        && (rs->notify_targets & forbidden_notify) == 0
        && rs->irq_mask == 0
        && (
            (rs->kernel_operations
                & ~(KERNEL_OPERATION_IRQ_POLICY
                    | KERNEL_OPERATION_DEVICE_POLICY)) == 0
        );
}

static bool blk_profile_matches(
    const struct privilege_profile *blk,
    bool ds_present,
    bool rs_present
)
{
    const uint32_t launcher_target =
        UINT32_C(1)
        << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER;
    const uint32_t optional_calls =
        (ds_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_DS) : 0)
        | (rs_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_RS) : 0);

    if (blk == NULL) {
        return true;
    }
    bool irq_mode =
        (blk->kernel_operations & KERNEL_OPERATION_IRQ_CONTROL) != 0;

    return blk->id == PRIVILEGE_PROFILE_BLK
        && bootstrap_manifest_fixed_name_matches_literal(blk->name, "BLK")
        && blk->operations
            == (
                PRIVILEGE_OPERATION_RECEIVE
                | PRIVILEGE_OPERATION_CALL
                | PRIVILEGE_OPERATION_REPLY
                | PRIVILEGE_OPERATION_REPLY_RECEIVE
            )
        && (blk->call_targets & launcher_target) == launcher_target
        && (blk->call_targets & ~(launcher_target | optional_calls)) == 0
        && blk->send_targets == 0
        && blk->notify_targets == 0
        && (
            irq_mode
                ? (
                    blk->kernel_operations
                        == (KERNEL_OPERATION_DEVICE_CONTROL
                            | KERNEL_OPERATION_IRQ_CONTROL)
                    && blk->irq_mask != 0
                    && (blk->irq_mask & ~platform_virtio_irq_mask()) == 0
                )
                : (
                    blk->kernel_operations == KERNEL_OPERATION_DEVICE_CONTROL
                    && blk->irq_mask == 0
                )
        );
}

static bool mfs_profile_matches(
    const struct privilege_profile *mfs,
    bool ds_present,
    bool rs_present,
    bool blk_present
)
{
    const uint32_t blk_target = UINT32_C(1) << PRIVILEGE_PROFILE_BLK;
    const uint32_t launcher_target =
        UINT32_C(1)
        << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER;
    const uint32_t optional_calls =
        (ds_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_DS) : 0)
        | (rs_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_RS) : 0);

    const bool mfs_uses_senda =
        mfs != NULL && (mfs->operations & PRIVILEGE_OPERATION_SENDA) != 0;
    const uint32_t mfs_expected_ops =
        PRIVILEGE_OPERATION_RECEIVE
        | PRIVILEGE_OPERATION_CALL
        | PRIVILEGE_OPERATION_REPLY
        | PRIVILEGE_OPERATION_REPLY_RECEIVE
        | (mfs_uses_senda ? PRIVILEGE_OPERATION_SENDA : 0);
    const uint32_t mfs_expected_send = mfs_uses_senda
        ? (UINT32_C(1) << PRIVILEGE_PROFILE_VFS) : 0;

    if (mfs == NULL) {
        return true;
    }
    return blk_present
        && mfs->id == PRIVILEGE_PROFILE_MFS
        && bootstrap_manifest_fixed_name_matches_literal(mfs->name, "MFS")
        && mfs->operations == mfs_expected_ops
        && (mfs->call_targets & (launcher_target | blk_target)) == (launcher_target | blk_target)
        && (mfs->call_targets & ~(launcher_target | blk_target | optional_calls)) == 0
        && mfs->send_targets == mfs_expected_send
        && mfs->notify_targets == 0
        && mfs->irq_mask == 0
        && mfs->kernel_operations == 0;
}

static bool net_profile_matches(
    const struct privilege_profile *net,
    bool ds_present,
    bool rs_present
)
{
    const uint32_t launcher_target =
        UINT32_C(1)
        << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER;
    const uint32_t optional_calls =
        (ds_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_DS) : 0)
        | (rs_present ? (UINT32_C(1) << PRIVILEGE_PROFILE_RS) : 0);
    const uint32_t expected_ops =
        PRIVILEGE_OPERATION_RECEIVE
        | PRIVILEGE_OPERATION_CALL
        | PRIVILEGE_OPERATION_REPLY
        | PRIVILEGE_OPERATION_REPLY_RECEIVE
        | PRIVILEGE_OPERATION_NOTIFY
        | PRIVILEGE_OPERATION_IPC_FILTER;

    if (net == NULL) {
        return true;
    }
    return net->id == PRIVILEGE_PROFILE_NET
        && bootstrap_manifest_fixed_name_matches_literal(net->name, "NET")
        && net->operations == expected_ops
        && (net->call_targets & launcher_target) == launcher_target
        && (net->call_targets & ~(launcher_target | optional_calls)) == 0
        && net->send_targets == 0
        && net->notify_targets == (UINT32_C(1) << PRIVILEGE_PROFILE_VFS)
        && net->kernel_operations
            == (KERNEL_OPERATION_DEVICE_CONTROL | KERNEL_OPERATION_IRQ_CONTROL)
        && net->irq_mask != 0
        && (net->irq_mask & ~platform_virtio_irq_mask()) == 0;
}

static bool vfs_mfs_senda_is_symmetric(
    const struct privilege_profile *profiles,
    size_t profile_count
)
{
    const struct privilege_profile *vfs =
        bootstrap_manifest_find_profile(profiles, profile_count, PRIVILEGE_PROFILE_VFS);
    const struct privilege_profile *mfs =
        bootstrap_manifest_find_profile(profiles, profile_count, PRIVILEGE_PROFILE_MFS);
    bool vfs_senda = vfs != NULL && (vfs->operations & PRIVILEGE_OPERATION_SENDA) != 0;
    bool mfs_senda = mfs != NULL && (mfs->operations & PRIVILEGE_OPERATION_SENDA) != 0;

    return vfs_senda == mfs_senda;
}

static bool stable_service_profiles_match(
    const struct privilege_profile *profiles,
    size_t profile_count
)
{
    const struct privilege_profile *ds =
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            PRIVILEGE_PROFILE_DS
        );
    const struct privilege_profile *sched =
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            PRIVILEGE_PROFILE_SCHED
        );
    const struct privilege_profile *rs =
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            PRIVILEGE_PROFILE_RS
        );
    const struct privilege_profile *blk =
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            PRIVILEGE_PROFILE_BLK
        );
    const struct privilege_profile *mfs =
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            PRIVILEGE_PROFILE_MFS
        );
    const struct privilege_profile *net =
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            PRIVILEGE_PROFILE_NET
        );
    const struct privilege_profile *ramfs =
        bootstrap_manifest_find_profile(profiles, profile_count, PRIVILEGE_PROFILE_RAMFS);
    bool ds_present = ds != NULL;
    bool sched_present = sched != NULL;
    bool rs_present = rs != NULL;
    bool blk_present = blk != NULL;
    bool mfs_present = mfs != NULL;
    bool net_present = net != NULL;
    bool mfs_root = mfs_present && ramfs == NULL;

    return ds_profile_matches(ds)
        && sched_profile_matches(sched, ds_present)
        && rs_profile_matches(rs, ds_present, sched_present)
        && blk_profile_matches(blk, ds_present, rs_present)
        && mfs_profile_matches(mfs, ds_present, rs_present, blk_present)
        && net_profile_matches(net, ds_present, rs_present)
        && core_service_profiles_match(
            profiles,
            profile_count,
            ds_present,
            sched_present,
            rs_present,
            blk_present,
            mfs_present,
            mfs_root
        )
        && io_service_profiles_match(
            profiles,
            profile_count,
            ds_present,
            sched_present,
            rs_present,
            blk_present,
            mfs_present,
            net_present,
            ramfs,
            mfs_root
        )
        && application_profile_matches(
            profiles,
            profile_count,
            ds_present,
            rs_present
        )
        && vfs_mfs_senda_is_symmetric(profiles, profile_count);
}

enum bootstrap_error bootstrap_manifest_validate_profile_table(
    const struct privilege_profile *profiles,
    size_t profile_count
)
{
    size_t index;

    if (
        profile_count == 0
        || profile_count > PRIVILEGE_PROFILE_CAPACITY
    ) {
        return BOOTSTRAP_ERROR_PROFILE;
    }
    for (index = 0; index < profile_count; ++index) {
        const struct privilege_profile *profile =
            &profiles[index];
        size_t character_index;
        size_t other;

        if (
            profile->id == 0
            || profile->id >= PRIVILEGE_PROFILE_CAPACITY
            || !bootstrap_manifest_fixed_name_is_canonical(profile->name)
            || profile->operations == 0
            || (
                profile->operations
                & ~PRIVILEGE_OPERATION_DEFINED_MASK
            ) != 0
            || (
                profile->call_targets != 0
                && (
                    profile->operations
                    & PRIVILEGE_OPERATION_CALL
                ) == 0
            )
            || (
                profile->send_targets != 0
                && (
                    profile->operations
                    & PRIVILEGE_OPERATION_SEND_FAMILY_MASK
                ) == 0
            )
            || (
                profile->notify_targets != 0
                && (
                    profile->operations
                    & PRIVILEGE_OPERATION_NOTIFY
                ) == 0
            )
        ) {
            return BOOTSTRAP_ERROR_PROFILE;
        }
        for (
            character_index = 0;
            character_index < PRIVILEGE_PROFILE_NAME_SIZE
                && profile->name[character_index] != '\0';
            ++character_index
        ) {
            unsigned char character =
                (unsigned char)profile->name[character_index];

            if (character < 0x20 || character > 0x7e) {
                return BOOTSTRAP_ERROR_PROFILE;
            }
        }
        for (other = 0; other < index; ++other) {
            if (
                profiles[other].id == profile->id
                || bootstrap_manifest_fixed_names_equal(
                    profiles[other].name,
                    profile->name
                )
            ) {
                return BOOTSTRAP_ERROR_PROFILE;
            }
        }
    }
    return BOOTSTRAP_OK;
}

static enum bootstrap_error validate_controller_profile(
    const struct privilege_profile *profiles,
    size_t profile_count,
    uint8_t controller_profile_id
)
{
    const struct privilege_profile *controller =
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            controller_profile_id
        );

    if (controller == NULL) {
        return BOOTSTRAP_ERROR_PROFILE;
    }
    if (
        controller->operations
            != (
                PRIVILEGE_OPERATION_RECEIVE
                | PRIVILEGE_OPERATION_REPLY
            )
        || controller->call_targets != 0
        || controller->send_targets != 0
        || controller->notify_targets != 0
        || controller->kernel_operations
            != KERNEL_OPERATION_BOOTSTRAP_CONTROL
    ) {
        return BOOTSTRAP_ERROR_PROFILE;
    }
    return BOOTSTRAP_OK;
}

static enum bootstrap_error validate_profile_target_closure(
    const struct privilege_profile *profiles,
    size_t profile_count,
    uint32_t *installed_profile_targets
)
{
    uint32_t targets = 0;
    size_t index;

    for (index = 0; index < profile_count; ++index) {
        targets |= UINT32_C(1) << profiles[index].id;
    }
    for (index = 0; index < profile_count; ++index) {
        if (
            (
                profiles[index].call_targets
                | profiles[index].send_targets
                | profiles[index].notify_targets
            ) & ~targets
        ) {
            return BOOTSTRAP_ERROR_PROFILE;
        }
    }
    *installed_profile_targets = targets;
    return BOOTSTRAP_OK;
}

static struct role_profile_ids find_role_profile_ids(
    const struct bootstrap_manifest *manifest
)
{
    struct role_profile_ids roles = {0};
    size_t index;

    for (index = 0; index < manifest->header.entry_count; ++index) {
        if (
            (
                manifest->entries[index].role_flags
                & BOOTSTRAP_ROLE_VM
            ) != 0
        ) {
            roles.vm_profile_id = manifest->entries[index].profile_id;
        }
        if (
            (
                manifest->entries[index].role_flags
                & BOOTSTRAP_ROLE_PM
            ) != 0
        ) {
            roles.pm_profile_id = manifest->entries[index].profile_id;
        }
        if (
            (
                manifest->entries[index].role_flags
                & BOOTSTRAP_ROLE_CONSOLE_OWNER
            ) != 0
        ) {
            roles.console_profile_id =
                manifest->entries[index].profile_id;
        }
    }
    return roles;
}

static enum bootstrap_error validate_standard_profile_operations(
    const struct privilege_profile *profiles,
    size_t profile_count,
    uint8_t controller_profile_id,
    const struct role_profile_ids *roles
)
{
    size_t index;
    bool mfs_root = roles->pm_profile_id != 0
        && bootstrap_manifest_find_profile(profiles, profile_count, PRIVILEGE_PROFILE_MFS) != NULL
        && bootstrap_manifest_find_profile(profiles, profile_count, PRIVILEGE_PROFILE_RAMFS) == NULL;

    if (
        roles->pm_profile_id != 0
        && (
            controller_profile_id
                != PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER
            || roles->vm_profile_id != PRIVILEGE_PROFILE_VM
            || roles->pm_profile_id != PRIVILEGE_PROFILE_PM
            || !stable_service_profiles_match(
                profiles,
                profile_count
            )
        )
    ) {
        return BOOTSTRAP_ERROR_PROFILE;
    }
    for (index = 0; index < profile_count; ++index) {
        if (profiles[index].id == PRIVILEGE_PROFILE_RS) {
            if (
                profiles[index].irq_mask != 0
                || (profiles[index].kernel_operations
                    & ~(KERNEL_OPERATION_IRQ_POLICY
                        | KERNEL_OPERATION_DEVICE_POLICY)) != 0
            ) {
                return BOOTSTRAP_ERROR_PROFILE;
            }
            continue;
        }
        if (profiles[index].id == PRIVILEGE_PROFILE_BLK) {
            bool irq_mode = (profiles[index].kernel_operations
                             & KERNEL_OPERATION_IRQ_CONTROL) != 0;

            if (
                irq_mode
                    ? (
                        profiles[index].kernel_operations
                            != (KERNEL_OPERATION_DEVICE_CONTROL
                                | KERNEL_OPERATION_IRQ_CONTROL)
                        || profiles[index].irq_mask == 0
                        || (profiles[index].irq_mask & ~platform_virtio_irq_mask()) != 0
                    )
                    : (
                        profiles[index].kernel_operations
                            != KERNEL_OPERATION_DEVICE_CONTROL
                        || profiles[index].irq_mask != 0
                    )
            ) {
                return BOOTSTRAP_ERROR_PROFILE;
            }
            continue;
        }
        if (profiles[index].id == PRIVILEGE_PROFILE_NET) {
            if (
                profiles[index].kernel_operations
                    != (KERNEL_OPERATION_DEVICE_CONTROL
                        | KERNEL_OPERATION_IRQ_CONTROL)
                || profiles[index].irq_mask == 0
                || (profiles[index].irq_mask & ~platform_virtio_irq_mask()) != 0
            ) {
                return BOOTSTRAP_ERROR_PROFILE;
            }
            continue;
        }
        if (profiles[index].id == PRIVILEGE_PROFILE_VFS) {
            if (
                profiles[index].irq_mask != 0
                || (profiles[index].kernel_operations
                    & ~(KERNEL_OPERATION_PLATFORM_CONTROL
                        | KERNEL_OPERATION_DEVICE_CONTROL)) != 0
            ) {
                return BOOTSTRAP_ERROR_PROFILE;
            }
            continue;
        }
        uint64_t expected_kernel_operations =
            profiles[index].id == controller_profile_id
            ? KERNEL_OPERATION_BOOTSTRAP_CONTROL
            : (
                profiles[index].id == roles->vm_profile_id
                 ? KERNEL_OPERATION_VM_HANDOFF | (mfs_root ? KERNEL_OPERATION_VM_FILE : 0)
                : (
                    profiles[index].id == roles->pm_profile_id
                    ? KERNEL_OPERATION_PM_CONTROL
                    : (
                        roles->pm_profile_id != 0
                        && profiles[index].id
                            == PRIVILEGE_PROFILE_TTY
                        ? KERNEL_OPERATION_TTY_CONTROL
                        : (
                            profiles[index].id
                                == PRIVILEGE_PROFILE_SCHED
                            ? KERNEL_OPERATION_SCHED_CONTROL
                            : 0
                        )
                    )
                )
            );

        if (
            profiles[index].irq_mask != 0
            || profiles[index].kernel_operations
                != expected_kernel_operations
        ) {
            return BOOTSTRAP_ERROR_PROFILE;
        }
    }
    return BOOTSTRAP_OK;
}

static enum bootstrap_error validate_console_profile(
    const struct privilege_profile *profile,
    uint8_t console_profile_id,
    uint32_t controller_target,
    bool ds_present
)
{
    uint32_t ds_target = ds_present
        ? (UINT32_C(1) << PRIVILEGE_PROFILE_DS)
        : 0;

    if (
        console_profile_id != PRIVILEGE_PROFILE_TTY
        || profile == NULL
        || profile->operations
            != (
                PRIVILEGE_OPERATION_RECEIVE
                | PRIVILEGE_OPERATION_CALL
                | PRIVILEGE_OPERATION_REPLY
                | PRIVILEGE_OPERATION_NOTIFY
            )
        || (
            profile->call_targets != controller_target
            && !(
                ds_present
                && profile->call_targets == (controller_target | ds_target)
            )
        )
        || profile->send_targets != 0
        || profile->notify_targets
            != (
                UINT32_C(1)
                << PRIVILEGE_PROFILE_VFS
            )
        || profile->kernel_operations
            != KERNEL_OPERATION_TTY_CONTROL
    ) {
        return BOOTSTRAP_ERROR_PROFILE;
    }
    return BOOTSTRAP_OK;
}

static enum bootstrap_error validate_entry_role_profile_id(
    const struct bootstrap_manifest_entry *entry
)
{
    if (
        entry->profile_id == PRIVILEGE_PROFILE_APPLICATION
        || (
            (
                entry->role_flags
                & BOOTSTRAP_ROLE_VM
            ) != 0
            && entry->profile_id != PRIVILEGE_PROFILE_VM
        )
        || (
            (
                entry->role_flags
                & BOOTSTRAP_ROLE_PM
            ) != 0
            && entry->profile_id != PRIVILEGE_PROFILE_PM
        )
    ) {
        return BOOTSTRAP_ERROR_PROFILE;
    }
    return BOOTSTRAP_OK;
}

static enum bootstrap_error validate_service_profile_operations(
    const struct bootstrap_manifest_entry *entry,
    const struct privilege_profile *profile,
    uint32_t controller_target,
    uint32_t installed_profile_targets
)
{
    const bool file_vm = entry->profile_id == PRIVILEGE_PROFILE_VM
        && (installed_profile_targets & (UINT32_C(1) << PRIVILEGE_PROFILE_MFS)) != 0
        && (installed_profile_targets & (UINT32_C(1) << PRIVILEGE_PROFILE_RAMFS)) == 0;
    const bool vfs_notifies_pm = profile != NULL
        && entry->profile_id == PRIVILEGE_PROFILE_VFS
        && (profile->operations & PRIVILEGE_OPERATION_NOTIFY) != 0
        && (installed_profile_targets & (UINT32_C(1) << PRIVILEGE_PROFILE_PM)) != 0;

    if (
        profile == NULL
        || profile->operations
            != (
                PRIVILEGE_OPERATION_RECEIVE
                | PRIVILEGE_OPERATION_CALL
                | (
                    (
                        entry->role_flags
                        & BOOTSTRAP_ROLE_VM
                    ) != 0
                     ? PRIVILEGE_OPERATION_REPLY | (file_vm ? PRIVILEGE_OPERATION_NOTIFY : 0)
                    : 0
                )
                | (
                    (
                        entry->role_flags
                        & BOOTSTRAP_ROLE_PM
                    ) != 0
                    ? (
                        PRIVILEGE_OPERATION_REPLY
                        | PRIVILEGE_OPERATION_REPLY_RECEIVE
                    )
                    : 0
                )
                | (
                    entry->profile_id
                        == PRIVILEGE_PROFILE_RAMFS
                    ? (
                        PRIVILEGE_OPERATION_REPLY
                        | PRIVILEGE_OPERATION_REPLY_RECEIVE
                    )
                    : 0
                )
                | (
                    entry->profile_id
                        == PRIVILEGE_PROFILE_VFS
                    ? (
                        PRIVILEGE_OPERATION_REPLY
                        | PRIVILEGE_OPERATION_REPLY_RECEIVE
                        | (vfs_notifies_pm ? PRIVILEGE_OPERATION_NOTIFY : 0)
                        | (
                            (
                                (installed_profile_targets & (UINT32_C(1) << PRIVILEGE_PROFILE_MFS)) != 0
                                && (profile->operations & PRIVILEGE_OPERATION_SENDA) != 0
                            )
                                ? PRIVILEGE_OPERATION_SENDA
                                : 0
                        )
                    )
                    : 0
                )
                | (
                    entry->profile_id
                        == PRIVILEGE_PROFILE_DS
                    ? (
                        PRIVILEGE_OPERATION_REPLY
                        | PRIVILEGE_OPERATION_REPLY_RECEIVE
                        | PRIVILEGE_OPERATION_NOTIFY
                    )
                    : 0
                )
                | (
                    entry->profile_id
                        == PRIVILEGE_PROFILE_SCHED
                    ? (
                        PRIVILEGE_OPERATION_REPLY
                        | PRIVILEGE_OPERATION_REPLY_RECEIVE
                    )
                    : 0
                )
                | (
                    entry->profile_id
                        == PRIVILEGE_PROFILE_RS
                    ? (
                        PRIVILEGE_OPERATION_REPLY
                        | PRIVILEGE_OPERATION_REPLY_RECEIVE
                        | PRIVILEGE_OPERATION_NOTIFY
                    )
                    : 0
                )
                | (
                    entry->profile_id
                        == PRIVILEGE_PROFILE_BLK
                    ? (
                        PRIVILEGE_OPERATION_REPLY
                        | PRIVILEGE_OPERATION_REPLY_RECEIVE
                    )
                    : 0
                )
                | (
                    entry->profile_id
                        == PRIVILEGE_PROFILE_MFS
                    ? (
                        PRIVILEGE_OPERATION_REPLY
                        | PRIVILEGE_OPERATION_REPLY_RECEIVE
                        | (
                            (profile->operations & PRIVILEGE_OPERATION_SENDA) != 0
                                ? PRIVILEGE_OPERATION_SENDA
                                : 0
                        )
                    )
                    : 0
                )
                | (
                    entry->profile_id
                        == PRIVILEGE_PROFILE_NET
                    ? (
                        PRIVILEGE_OPERATION_REPLY
                        | PRIVILEGE_OPERATION_REPLY_RECEIVE
                        | PRIVILEGE_OPERATION_NOTIFY
                        | PRIVILEGE_OPERATION_IPC_FILTER
                    )
                    : 0
                )
            )
        || (profile->call_targets & controller_target) == 0
        || (
            profile->call_targets & ~installed_profile_targets
        ) != 0
        || (
            profile->call_targets
            & (UINT32_C(1) << entry->profile_id)
        ) != 0
        || (
            entry->profile_id == PRIVILEGE_PROFILE_DS
            && profile->call_targets != controller_target
        )
        || (
            entry->profile_id == PRIVILEGE_PROFILE_SCHED
            && (
                profile->call_targets
                & ~(
                    controller_target
                    | (
                        (
                            installed_profile_targets
                            & (UINT32_C(1) << PRIVILEGE_PROFILE_DS)
                        )
                    )
                )
            ) != 0
        )
        || (
            entry->profile_id == PRIVILEGE_PROFILE_RS
            && (
                profile->call_targets
                & ~(
                    controller_target
                    | (
                        installed_profile_targets
                        & (
                            (UINT32_C(1) << PRIVILEGE_PROFILE_DS)
                            | (UINT32_C(1) << PRIVILEGE_PROFILE_SCHED)
                            | (UINT32_C(1) << PRIVILEGE_PROFILE_PM)
                            | (UINT32_C(1) << PRIVILEGE_PROFILE_VFS)
                        )
                    )
                )
            ) != 0
        )
        || (
            entry->profile_id == PRIVILEGE_PROFILE_BLK
            && (
                profile->call_targets
                & ~(
                    controller_target
                    | (
                        installed_profile_targets
                        & (
                            (UINT32_C(1) << PRIVILEGE_PROFILE_DS)
                            | (UINT32_C(1) << PRIVILEGE_PROFILE_RS)
                        )
                    )
                )
            ) != 0
        )
        || (
            entry->profile_id == PRIVILEGE_PROFILE_MFS
            && (
                (profile->call_targets & (UINT32_C(1) << PRIVILEGE_PROFILE_BLK)) == 0
                || (
                    profile->call_targets
                    & ~(
                        controller_target
                        | (
                            installed_profile_targets
                            & (
                                (UINT32_C(1) << PRIVILEGE_PROFILE_DS)
                                | (UINT32_C(1) << PRIVILEGE_PROFILE_RS)
                                | (UINT32_C(1) << PRIVILEGE_PROFILE_BLK)
                            )
                        )
                    )
                ) != 0
            )
        )
        || (
            entry->profile_id == PRIVILEGE_PROFILE_NET
            && (
                profile->call_targets
                & ~(
                    controller_target
                    | (
                        installed_profile_targets
                        & (
                            (UINT32_C(1) << PRIVILEGE_PROFILE_DS)
                            | (UINT32_C(1) << PRIVILEGE_PROFILE_RS)
                        )
                    )
                )
            ) != 0
        )
        || profile->send_targets != (
            (entry->profile_id == PRIVILEGE_PROFILE_VFS
                && (installed_profile_targets & (UINT32_C(1) << PRIVILEGE_PROFILE_MFS)) != 0
                && (profile->operations & PRIVILEGE_OPERATION_SENDA) != 0)
                ? (UINT32_C(1) << PRIVILEGE_PROFILE_MFS)
            : (entry->profile_id == PRIVILEGE_PROFILE_MFS
                && (profile->operations & PRIVILEGE_OPERATION_SENDA) != 0)
                ? (UINT32_C(1) << PRIVILEGE_PROFILE_VFS)
            : 0
        )
        || (
            (
                entry->profile_id == PRIVILEGE_PROFILE_DS
                || entry->profile_id == PRIVILEGE_PROFILE_RS
            )
            ? (
                profile->notify_targets == 0
                || (
                    profile->notify_targets
                    & ~(
                        installed_profile_targets
                        & ~controller_target
                        & ~(UINT32_C(1) << entry->profile_id)
                    )
                ) != 0
            )
             : profile->notify_targets != (
                 (file_vm || entry->profile_id == PRIVILEGE_PROFILE_NET)
                     ? (UINT32_C(1) << PRIVILEGE_PROFILE_VFS)
                 : (vfs_notifies_pm ? (UINT32_C(1) << PRIVILEGE_PROFILE_PM) : 0)
             )
        )
    ) {
        return BOOTSTRAP_ERROR_PROFILE;
    }
    return BOOTSTRAP_OK;
}

static enum bootstrap_error validate_entry_profile_relationships(
    const struct bootstrap_manifest *manifest,
    const struct privilege_profile *profiles,
    size_t profile_count,
    uint8_t controller_profile_id,
    uint32_t installed_profile_targets,
    uint8_t console_profile_id
)
{
    uint32_t controller_target = UINT32_C(1) << controller_profile_id;
    bool ds_present =
        bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            PRIVILEGE_PROFILE_DS
        ) != NULL;
    size_t index;

    for (index = 0; index < manifest->header.entry_count; ++index) {
        const struct bootstrap_manifest_entry *entry =
            &manifest->entries[index];
        const struct privilege_profile *profile;
        enum bootstrap_error error;

        if (entry->profile_id == controller_profile_id) {
            if (
                (
                    entry->role_flags
                    & BOOTSTRAP_ROLE_CONTROLLER
                ) == 0
            ) {
                return BOOTSTRAP_ERROR_PROFILE;
            }
            continue;
        }
        if (
            (
                entry->role_flags
                & BOOTSTRAP_ROLE_CONSOLE_OWNER
            ) != 0
        ) {
            profile = bootstrap_manifest_find_profile(
                profiles,
                profile_count,
                entry->profile_id
            );
            error = validate_console_profile(
                profile,
                console_profile_id,
                controller_target,
                ds_present
            );
            if (error != BOOTSTRAP_OK) {
                return error;
            }
            continue;
        }
        error = validate_entry_role_profile_id(entry);
        if (error != BOOTSTRAP_OK) {
            return error;
        }
        profile = bootstrap_manifest_find_profile(
            profiles,
            profile_count,
            entry->profile_id
        );
        error = validate_service_profile_operations(
            entry,
            profile,
            controller_target,
            installed_profile_targets
        );
        if (error != BOOTSTRAP_OK) {
            return error;
        }
    }
    if (!vfs_mfs_senda_is_symmetric(profiles, profile_count)) {
        return BOOTSTRAP_ERROR_PROFILE;
    }
    return BOOTSTRAP_OK;
}

enum bootstrap_error
bootstrap_manifest_validate_profile_relationships(
    const struct bootstrap_manifest *manifest,
    const struct privilege_profile *profiles,
    size_t profile_count,
    uint8_t controller_profile_id
)
{
    struct role_profile_ids roles;
    uint32_t installed_profile_targets;
    enum bootstrap_error error;

    error = validate_controller_profile(
        profiles,
        profile_count,
        controller_profile_id
    );
    if (error != BOOTSTRAP_OK) {
        return error;
    }
    error = validate_profile_target_closure(
        profiles,
        profile_count,
        &installed_profile_targets
    );
    if (error != BOOTSTRAP_OK) {
        return error;
    }
    roles = find_role_profile_ids(manifest);
    error = validate_standard_profile_operations(
        profiles,
        profile_count,
        controller_profile_id,
        &roles
    );
    if (error != BOOTSTRAP_OK) {
        return error;
    }
    return validate_entry_profile_relationships(
        manifest,
        profiles,
        profile_count,
        controller_profile_id,
        installed_profile_targets,
        roles.console_profile_id
    );
}
