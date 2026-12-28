# Security Policy

## Overview

Cruzeiro Kernel (CZK) is developed under the Cruzeiro Open Computing Project (COCP).

Security, memory integrity, process isolation, and system stability are fundamental objectives of the project.

Cruzeiro Kernel is currently under active development and has not yet reached its first stable release. It should not be considered suitable for production or security-critical environments.

## Supported Versions

During the pre-1.0 development phase, security fixes are applied primarily to the main development branch.

| Version or Branch | Supported |
| --- | --- |
| `main` | :white_check_mark: |
| Previous development releases | :x: |
| Experimental architectures | :x: |
| Unmaintained branches | :x: |

This policy will be revised upon the release of Cruzeiro OS 1.0.0.

## Reporting a Vulnerability

Security vulnerabilities should be reported privately through the GitHub Security Advisories interface of this repository.

Please do not disclose security vulnerabilities through public issues, pull requests, discussions, or other public channels before the report has been evaluated.

A vulnerability report should include, whenever possible:

- A description of the vulnerability.
- The affected commit, version, or branch.
- The affected architecture and subsystem.
- Steps to reproduce the issue.
- Expected and observed behavior.
- Potential security impact.
- Relevant logs, crash dumps, or supporting evidence.
- A proposed mitigation, if available.

## Scope

Security reports may include, but are not limited to:

- Privilege escalation.
- Kernel memory corruption.
- Userspace and kernel isolation failures.
- Unauthorized memory access.
- System call validation failures.
- Executable loader vulnerabilities.
- Filesystem and device access vulnerabilities.
- Denial of service.
- Integer overflows and undefined behavior with security implications.
- Build system and software supply chain vulnerabilities.

## Response Process

The project aims to meet the following response targets:

| Stage | Target |
| --- | --- |
| Initial acknowledgment | Within 7 calendar days |
| Preliminary assessment | Within 14 calendar days |
| Status updates | At least every 14 calendar days while under active investigation |
| Resolution | According to severity and technical complexity |

These are best-effort targets rather than contractual guarantees.

Accepted reports will be investigated, prioritized according to their security impact, and addressed through appropriate fixes or mitigations.

If a report is declined, the project will aim to provide an explanation of the decision.

## Coordinated Vulnerability Disclosure

The project encourages coordinated vulnerability disclosure.

Researchers are requested to allow a reasonable period for investigation, remediation, and preparation of a security advisory before publicly disclosing vulnerability details.

Disclosure timelines may be agreed upon between the reporter and the project maintainers.

When appropriate, the project may request a CVE identifier and publish a GitHub Security Advisory.

## Researcher Recognition

Security researchers who responsibly report valid vulnerabilities may receive public acknowledgment, subject to their consent.

The project does not currently operate a paid bug bounty program.

## Good-Faith Security Research

The Cruzeiro Open Computing Project welcomes good-faith security research conducted on systems that researchers own or are authorized to test.

Researchers should avoid unauthorized access, privacy violations, data destruction, and disruption of third-party systems.

## Policy Maintenance

This security policy may be updated as the project evolves, supported architectures change, and stable releases become available.

---

Cruzeiro Open Computing Project (COCP)
