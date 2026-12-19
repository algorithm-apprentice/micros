.section .text, "ax", @progbits
.balign 4
.globl vm_scratch_preemption_vm_hook
.type vm_scratch_preemption_vm_hook, @function
vm_scratch_preemption_vm_hook:
.globl vm_scratch_preemption_vm_hook_trap
vm_scratch_preemption_vm_hook_trap:
    ebreak
.globl vm_scratch_preemption_vm_hook_spin
vm_scratch_preemption_vm_hook_spin:
    j vm_scratch_preemption_vm_hook_spin
.globl vm_scratch_preemption_vm_hook_resume
vm_scratch_preemption_vm_hook_resume:
    ret
.size vm_scratch_preemption_vm_hook, . - vm_scratch_preemption_vm_hook

.balign 4
.globl vm_scratch_preemption_stale_load
.type vm_scratch_preemption_stale_load, @function
vm_scratch_preemption_stale_load:
.globl vm_scratch_preemption_stale_load_fault
vm_scratch_preemption_stale_load_fault:
    ld a0, 0(a0)
.globl vm_scratch_preemption_stale_load_unexpected
vm_scratch_preemption_stale_load_unexpected:
    ebreak
1:
    j 1b
.size vm_scratch_preemption_stale_load, . - vm_scratch_preemption_stale_load
