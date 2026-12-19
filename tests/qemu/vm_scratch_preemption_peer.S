.section .text, "ax", @progbits
.balign 4
.globl vm_scratch_preemption_peer_hold
.type vm_scratch_preemption_peer_hold, @function
vm_scratch_preemption_peer_hold:
.globl micros_vm_scratch_preemption_peer_hold_trap
micros_vm_scratch_preemption_peer_hold_trap:
    ebreak
.globl micros_vm_scratch_preemption_peer_hold_resume
micros_vm_scratch_preemption_peer_hold_resume:
    ret
.size vm_scratch_preemption_peer_hold, . - vm_scratch_preemption_peer_hold

.balign 4
.globl vm_scratch_preemption_peer_run
.type vm_scratch_preemption_peer_run, @function
vm_scratch_preemption_peer_run:
.globl micros_vm_scratch_preemption_peer_run_trap
micros_vm_scratch_preemption_peer_run_trap:
    ebreak
.globl micros_vm_scratch_preemption_peer_run_resume
micros_vm_scratch_preemption_peer_run_resume:
    ret
.size vm_scratch_preemption_peer_run, . - vm_scratch_preemption_peer_run
