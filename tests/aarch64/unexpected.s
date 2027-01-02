/* SPDX-License-Identifier: Apache-2.0 */
// Replace only the probe in the negative test ELF. Same PC, wrong BRK.
.text
.global a64_probe
.global a64_probe_pc
.type a64_probe, %function
a64_probe:
a64_probe_pc:
    brk #0xa1
    ret
.size a64_probe, . - a64_probe
