"""Finite callback groups and current lifetime/effect qualifications."""

from dataclasses import dataclass


@dataclass(frozen=True)
class Carrier:
    expression: str
    parameter: str
    prefix: tuple[int, ...] = ()


@dataclass(frozen=True)
class CallbackGroup:
    identifier: str
    source_prefix: str
    header: str
    types: tuple[str, ...]
    carriers: tuple[Carrier, ...]
    members: tuple[tuple[str, int | None, tuple[tuple[str, str], ...]], ...]
    constructors: tuple[tuple[str, str], ...]


PM_UNIT = "servers/pm/pm_service_backend.c"
VM_UNIT = "servers/vm/vm_service_backend.c"
VFS_UNIT = "servers/vfs/vfs_service.c"
TTY_UNIT = "servers/tty/tty_service.c"
RAMFS_UNIT = "servers/ramfs/ramfs_service.c"

PM_PROVIDERS = (
    ("reserve", "service_backend_reserve"),
    ("abort_reserved", "service_backend_abort_reserved"),
    ("prepare_execution", "service_backend_prepare"),
    ("abort_prepared", "service_backend_abort_prepared"),
    ("activate", "service_backend_activate"),
    ("exit_begin", "service_backend_exit_begin"),
    ("exit_detach", "service_backend_exit_detach"),
    ("release_exited_process", "service_backend_release"),
    ("grant_create", "service_backend_grant_create"),
    ("grant_revoke", "service_backend_grant_revoke"),
    ("grant_copy_from", "service_backend_grant_copy"),
    ("call", "service_backend_call"),
    ("reply", "service_backend_reply"),
)
VM_PROVIDERS = (
    ("copy_from", "vm_backend_copy"), ("load_begin", "vm_backend_begin"),
    ("scratch_map", "vm_backend_map"), ("scratch_page", "vm_backend_scratch"),
    ("scratch_commit", "vm_backend_scratch_commit"), ("freeze", "vm_backend_freeze"),
    ("abort_load", "vm_backend_abort"), ("commit_load", "vm_backend_commit"),
    ("exit_release", "vm_backend_exit"),
)
VFS_PROVIDERS = (
    "client_validate", "client_copy", "backend_grant_create",
    "backend_grant_revoke", "ramfs_call", "tty_call",
)

GROUPS = (
    CallbackGroup(
        "kernel-visitor", "kernel/memory/user_address_space_mapping.c",
        "include/micros/user_address_space.h", ("user_mapping_walk", "micros_user_mapping_visitor"),
        (Carrier("walk", "walk"),),
        (("visitor", 16, (
            ("kernel/vm/vm_snapshot_validation.c", "count_mapping"),
            ("kernel/vm/vm_snapshot_transport.c", "vm_snapshot_stream_mapping"),
        )),),
        (
            ("kernel/vm/vm_snapshot_validation.c", "vm_snapshot_capture_plan"),
            ("kernel/vm/vm_snapshot_emit.c", "vm_snapshot_emit_plan"),
        ),
    ),
    CallbackGroup(
        "vm-snapshot-sink", "kernel/vm/", "kernel/vm/vm_snapshot_transport.h",
        ("vm_snapshot_plan", "vm_snapshot_destination", "vm_snapshot_stream", "vm_snapshot_sink"),
        (Carrier("stream", "stream"), Carrier("sink", "sink"),
         Carrier("write", "write"), Carrier("compare", "compare")),
        tuple((member, offset, (
            ("kernel/vm/vm_snapshot.c", "write_chunk"),
            ("kernel/vm/vm_snapshot_validation.c", "vm_snapshot_compare_chunk"),
        )) for member, offset in (("sink", 8), ("", None))),
        (("kernel/vm/vm_snapshot.c", "micros_vm_snapshot_prepare"),
         ("kernel/vm/vm_snapshot_validation.c", "vm_snapshot_compare_plan")),
    ),
    CallbackGroup(
        "pm-translation", "kernel/pm/pm_control_syscall_core.c",
        "kernel/pm/pm_control_syscall_core.h", ("micros_pm_control_output_translate",),
        (Carrier("translate", "translate"),),
        (("", None, (("kernel/pm/pm_control_syscall_runtime.c", "translate_output"),)),),
        (("kernel/pm/pm_control_syscall_runtime.c", "micros_pm_control_syscall_prepare_output"),),
    ),
    CallbackGroup(
        "pm-backend", "servers/pm/", "servers/pm/pm_coordinator.h",
        ("micros_pm_coordinator_backend", "pm_coordinator_spawn", "coordinator_exit_transaction"),
        (Carrier("backend", "backend"), Carrier("spawn->backend", "spawn", (8,)), Carrier("exit->backend", "exit", (8,))),
        tuple((member, index * 8, ((PM_UNIT, provider),)) for index, (member, provider) in enumerate(PM_PROVIDERS)),
        ((PM_UNIT, "pm_service_backend_get"),),
    ),
    CallbackGroup(
        "vm-backend", "servers/vm/", "servers/vm/vm_service_core.h",
        ("micros_vm_service_backend",), (Carrier("backend", "backend"),),
        tuple((member, index * 8, ((VM_UNIT, provider),)) for index, (member, provider) in enumerate(VM_PROVIDERS)),
        ((VM_UNIT, "micros_vm_service_runtime_backend"),),
    ),
    CallbackGroup(
        "vfs-io", "servers/vfs/", "servers/vfs/vfs_core.h",
        ("micros_vfs_io",), (Carrier("io", "io"),),
        tuple((member, index * 8, ((VFS_UNIT, member),)) for index, member in enumerate(VFS_PROVIDERS)),
        ((VFS_UNIT, "micros_service_main"),),
    ),
    CallbackGroup(
        "tty-uart", "servers/tty/", "servers/tty/tty_uart.h",
        ("micros_tty_uart_bus", "tty_service_deferred_write"),
        (Carrier("bus", "bus"), Carrier("write->source", "context", (0,))),
        (("read", 0, ((TTY_UNIT, "uart_read"),)), ("write", 8, ((TTY_UNIT, "uart_write"),))),
        ((TTY_UNIT, "micros_service_main"),),
    ),
    CallbackGroup(
        "tty-copy", "servers/tty/", "servers/tty/tty_service_core.h",
        ("micros_tty_service_io",), (Carrier("io", "io"),),
        (("copy", 0, ((TTY_UNIT, "service_copy"),)),),
        ((TTY_UNIT, "micros_service_main"),),
    ),
    CallbackGroup(
        "ramfs-copy", "servers/ramfs/", "servers/ramfs/ramfs_core.h",
        ("micros_ramfs_io",), (Carrier("io", "io"),),
        (("copy", 0, ((RAMFS_UNIT, "service_copy"),)),),
        ((RAMFS_UNIT, "micros_service_main"),),
    ),
)

# These qualify the current protected epoch and complete callback effect graph,
# not historical source transport or a behavioral oracle.
CURRENT_CALLBACK_FUNCTIONS = {
    ('kernel/memory/user_address_space_mapping.c', 'micros_user_address_space_snapshot_visit_prevalidated'): '1d9a0da319a91b3b474747cde4c23bb240f50670f9bf45f158ab64b922d5c313',
    ('kernel/tests/memory/address_space_handoff_test_tty.c', 'verify_tty_stage_1107'): '97d29eac5e78207b07d9e24b34bea692a8197f036ae38271e9f0efe7f5820970',
    ('kernel/vm/vm_snapshot.c', 'clear_bytes'): 'a272f22bb9a32ec043d795d268f8bc33472da51424440d69f81be3c320006854',
    ('kernel/vm/vm_snapshot.c', 'copy_bytes'): '60a4c555973143a4f676ece1ff40e7a20589c3098f7ccce6b5f85a5cb085121d',
    ('kernel/vm/vm_snapshot.c', 'micros_vm_snapshot_prepare'): '231257287ad7c667351d46e28a50e0d40cbc9d8d7531660a09ba5f4cdc3c93d7',
    ('kernel/vm/vm_snapshot.c', 'publish_result'): '2b4f6cd8351160943841af44e89c7c8004370cd6fe7f4c52bf4216ea197a04bb',
    ('kernel/vm/vm_snapshot.c', 'write_chunk'): '8b7803a20f3b46c8e423b431da5cfe0f395fc2bb7b4cb7aac121b7b9d7f8d267',
    ('kernel/vm/vm_snapshot_emit.c', 'vm_snapshot_emit_plan'): '371560076a54d93378d764e11af875628d38a92517ed36946db76b22f242e743',
    ('kernel/vm/vm_snapshot_emit.c', 'vm_snapshot_write_and_compare'): '4dde6ebef03a267adc87edfd481e9d1842c587bf427228575354f995ce2067ad',
    ('kernel/vm/vm_snapshot_transport.c', 'append_bytes'): '43e7eb930c96c86d71673f22e1e188b8d06a4c6b2a111bb0996dcf19b2499e69',
    ('kernel/vm/vm_snapshot_transport.c', 'append_frames'): '8cce78b3a1c48ec9a713996e0c210d951b35d108b487b9e4cd5968eb807cb187',
    ('kernel/vm/vm_snapshot_transport.c', 'append_header'): '1835adf959f8453bc4043556a1482d62d4e3655ce983088537da326b6e289e93',
    ('kernel/vm/vm_snapshot_transport.c', 'append_ranges'): 'ac914fc2c5c1a9f0219cda732c2fc9d90ccf78a8c25217186b5c965be14661ff',
    ('kernel/vm/vm_snapshot_transport.c', 'append_zeros'): '1e402fc59b9eee594f49e34e5a8f9a93752c2bc8480d878339d769567fea1c6b',
    ('kernel/vm/vm_snapshot_transport.c', 'flush_page'): 'd8774f0cd0fb59c51f799ebc7a803b97d23006aea9d59c4d16711b0a4020fa8d',
    ('kernel/vm/vm_snapshot_transport.c', 'vm_snapshot_stream_begin'): '74b61331b3049b2465abeaa2ecdc13261652371589fb526491c5ab61927b6de8',
    ('kernel/vm/vm_snapshot_transport.c', 'vm_snapshot_stream_finish'): '467a9a187f5a2b7a9e5312e018e912f2baa9c35469dba6c33bf990184209dddd',
    ('kernel/vm/vm_snapshot_transport.c', 'vm_snapshot_stream_mapping'): 'f7d9c33ca1c2c8a564891a54bf2046a264261a710b8e7443b90fa4c4e8a4069d',
    ('kernel/vm/vm_snapshot_validation.c', 'count_mapping'): '1c840a9e176515ebd6c87aefb629b186072c947d74dcbb3be09fb16e7e106e58',
    ('kernel/vm/vm_snapshot_validation.c', 'micros_vm_snapshot_binding_matches_manifest'): 'a871a51e881ce0f31d5b241a15ab49bb53196c57ebe7c7a6db2763b41480c76e',
    ('kernel/vm/vm_snapshot_validation.c', 'micros_vm_snapshot_validate_current'): 'c60be22406bd3e781ae7c4a00201d9acf569d20a747254ba3cf01399f9c3240a',
    ('kernel/vm/vm_snapshot_validation.c', 'summary_matches'): 'bc5adebac805ddb4c1fe06a9f43c95b8823a835ffbcd3c7c1850a5dce4cc4001',
    ('kernel/vm/vm_snapshot_validation.c', 'vm_snapshot_capture_plan'): '305aed7fb46443b5fae1e5062a4e3601a28f57d083aeafe48030c91f8013c22f',
    ('kernel/vm/vm_snapshot_validation.c', 'vm_snapshot_compare_chunk'): 'e78367e3ef31554cfa047b6c3f19d557f9d777075b0c606bcc54a6114698905e',
    ('kernel/vm/vm_snapshot_validation.c', 'vm_snapshot_compare_plan'): 'a216b70f749384f574f19d41c129b43ff7d5947217f7edc92a3aab84941bfbdc',
    ('kernel/vm/vm_snapshot_validation.c', 'vm_snapshot_destination_is_valid'): 'b5ccf38043b33e863d21c6e8a4ddda4e2689e7b6dd47929a40c53b598c0d2bcc',
    ('kernel/vm/vm_snapshot_validation.c', 'vm_snapshot_find_vm'): 'c9e9c7008d2f481a799b440343a404a454912b062575afa90eabc94abee374d1',
}
CURRENT_CALLBACK_HEADERS = {
    'kernel/vm/vm_snapshot_transport.h': '51775fa701f9e582580f636078e4b92e808d604aef26611a172563b731205841',
    'servers/tty/tty_uart.h': '02fd31912932c27d0171a830bd8c8642b72315ef8c16f8be5c40b9a6e438d7ff',
    'servers/tty/tty_service_core.h': '9bf892ac77af849567889d7e63f20f973ca5db99a366577c0bd40a167363c6b8',
    'servers/vfs/vfs_core.h': 'c5cf87f7d1d7d7d00c99bb0b7e8df443777bef63cff684f9a6821994aaeb0e6d',
}

CURRENT_PM_CALLBACK_FUNCTIONS = {
    ('servers/pm/pm_coordinator_requests.c', 'reserve_public_child'): 'f0a955cef30565dadbf3ab1c449acd4c91339dbe71be11786d79beb98fb871ec',
}

CURRENT_TTY_CALLBACK_FUNCTIONS = {
    ('servers/tty/tty_uart.c', 'micros_tty_uart_initialize'): '92743d8a084ac7c5950d3f2f1d90c0d68e8ffefe542274f2d22e3a6ecad5dd54',
    ('servers/tty/tty_uart.c', 'micros_tty_uart_consume_input'): 'e01df3baad2ad82d9213e4a04545ccb723046ac976eee25a698b96d300ef7771',
    ('servers/tty/tty_uart.c', 'receive_available'): '196ad8b93406cc5813528cf61994908ecc13b749fc1b12077dcedcc9f7091176',
    ('servers/tty/tty_uart.c', 'update_transmit_interrupt'): '2245ab4e985124d748a13030568745a9b6fa047108c80232d024e046052db18a',
    ('servers/tty/tty_uart.c', 'transmit_available'): '24fdbc7f31a2337386062880c31bb5b69ff0e74366f1b1d492bb8c572d850d16',
    ('servers/tty/tty_uart.c', 'micros_tty_uart_commit_output'): '29ffce3a89fb01c7c4f9d29005455628ea21ed93f02f7fc8f6035f9e665bc75d',
    ('servers/tty/tty_uart.c', 'micros_tty_uart_echo'): 'f73548b11b94781f398c96a375faa0ed62b27084c31b74a21253c3dece6687fc',
    ('servers/tty/tty_uart.c', 'micros_tty_uart_drain'): '0bb9fb800b280163a81efcf98f9764988ea11ee8b521aada3c10e9105effe98b',
    ('servers/tty/tty_service_read.c', 'micros_tty_service_complete_read'): 'dca3a563aedd8bd54381282d4ecbc630ebc7243d96f45daccab9405074a8b420',
    ('servers/tty/tty_service_read.c', 'micros_tty_service_receive_byte'): 'e654486364b3d5a589c51218c0e0467aaf34945f01ef89b59ce1d51d1bff89b9',
    ('servers/tty/tty_service_read.c', 'tty_service_handle_submit_read'): 'd24742fc855499251e1ac6ecc36643c7611dca11cf9cf758888ad01432209bba',
    ('servers/tty/tty_service_write.c', 'progress_write'): 'a4d6a6115606d3b97e47c660dfe1a3dcee2a349062587b20bee8aa7744f64809',
    ('servers/tty/tty_service_write.c', 'micros_tty_service_complete_write'): '4627498082e90da83f1d8d965e573fba6f13cbfb8cc56009065e67bc2e665e28',
    ('servers/tty/tty_service_write.c', 'tty_service_handle_submit_write'): 'f4402f4f64e3c420bbf8cb7cf4c117063cd318f69818b27464ac6a185602b334',
    ('servers/tty/tty_service_validate.c', 'tty_service_io_is_valid'): 'bee8e868371c14fdd18298e3ba7484fcc742ee085767dadf941e92defc3b6a09',
    ('servers/tty/tty_service_core.c', 'micros_tty_service_handle_call'): '2c66d8647c28cb8d0cabf76a5762600a60b7e2ea425f76e9f72f782b2b169a7a',
    ('servers/tty/tty_diagnostic.c', 'micros_tty_diagnostic_progress'): '8108c72749f6235c94b5fb6d8edca02673232783f9f3005496f593f2d3d6963a',
    ('servers/tty/tty_service.c', 'handle_irq'): '6cb13c7133adf42a8a5de55f0d96833a6a022e89ef0741ebe42ec6ad1e545800',
    ('servers/tty/tty_service.c', 'handle_call'): 'b2f5c14d080736fa2390567b60476318515a8c0d72e435c9b75e33f14e870148',
    ('servers/tty/tty_service.c', 'read_deferred_uart'): 'f95c87a3447bf5a67afc0577311e77cd9e835223cb9b48431dd497b69df2e93c',
    ('servers/tty/tty_service.c', 'defer_uart_write'): '0e9516014c2a28dc9907cbec4eafe59e2f7317529d0bf168edfcef103af4fb81',
    ('servers/tty/tty_service.c', 'prepare_ready_interrupt_race'): '87680e0ae5d9773e0fcb3b7284a4f8a825223b341ddaa62a29b946c65ced4e90',
    ('servers/tty/tty_service.c', 'micros_service_main'): '5ca7a4b653bf536412432446bd6414200f11a71e08e3cdbb00b75222ba363010',
}

CURRENT_VFS_CALLBACK_FUNCTIONS = {
    ('servers/vfs/vfs_console.c', 'vfs_console_handle_write'): 'bfce012daadcf94cb96133290231b0cd53f7797b2cfb75e2cf3677b54a3d2589',
    ('servers/vfs/vfs_console.c', 'collect_tty_completion'): 'de1e5fce4afae294b7b00db58a010779e42e77f38a5a4fde512efc401e6b7484',
    ('servers/vfs/vfs_console.c', 'vfs_console_cleanup_pending_operation'): 'c6ac863083576933e63fa843f6c8d22dacefd56b48064e6b56a2aed001f3dee4',
    ('servers/vfs/vfs_console.c', 'vfs_console_handle_notification'): 'e3e94472cfe428b0cd36830f6ad592eb108a4e1a4dc363289755de1eb64c9dc1',
    ('servers/vfs/vfs_console.c', 'submit_test_drain'): 'ff1e2080a7b08de568a2fd429230b5daaf03bacaf247b1af4e51ac6bfcf70c59',
}
