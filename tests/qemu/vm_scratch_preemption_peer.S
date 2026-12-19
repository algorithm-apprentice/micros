.section .text, "ax", @progbits
.balign 4
.globl vm_scratch_preemption_peer_hold
.type vm_scratch_preemption_peer_hold, @function
vm_scratch_preemption_peer_hold:
.globl vm_scratch_preemption_peer_hold_trap
vm_scratch_preemption_peer_hold_trap:
    ebreak
.globl vm_scratch_preemption_peer_hold_resume
vm_scratch_preemption_peer_hold_resume:
    ret
.size vm_scratch_preemption_peer_hold, . - vm_scratch_preemption_peer_hold

.balign 4
.globl vm_scratch_preemption_peer_run
.type vm_scratch_preemption_peer_run, @function
vm_scratch_preemption_peer_run:
.globl vm_scratch_preemption_peer_run_trap
vm_scratch_preemption_peer_run_trap:
    ebreak
.globl vm_scratch_preemption_peer_run_resume
vm_scratch_preemption_peer_run_resume:
    ret
.size vm_scratch_preemption_peer_run, . - vm_scratch_preemption_peer_run
