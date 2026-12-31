/* SPDX-License-Identifier: Apache-2.0 */
.text
.global a64_probe
.global a64_probe_pc
.type a64_probe, %function
a64_probe:
a64_probe_pc:
    brk #0xa0
    ret
.size a64_probe, . - a64_probe
