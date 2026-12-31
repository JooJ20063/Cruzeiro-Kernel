# Presentation only. Keep diagnostics on their original streams and let
# Make see each tool's exit code. V=1 and dry runs show the actual recipes.
V ?= 0
short_flags := $(filter-out -%,$(firstword $(MAKEFLAGS)))
verbose := $(or $(filter 1,$(V)),$(findstring n,$(short_flags)))
Q := $(if $(verbose),,@)
step = $(Q)
run_grub = $(Q)$(1)

ifeq ($(verbose),)
# Use xorriso's quiet mode and strip its remaining banner, not diagnostics.
grub_log := $(BUILD_DIR)/grub-mkrescue.log
define run_grub
$(call step,ISO,$(ISO_IMAGE)) $(1) -quiet >"$(grub_log)" 2>&1 || \
	{ rc=$$?; cat "$(grub_log)" >&2; exit $$rc; }; \
sed '/^xorriso .*RockRidge filesystem manipulator/d; /^$$/d' "$(grub_log)" >&2
endef

ifeq ($(findstring s,$(short_flags)),)
# MAKE_TERMOUT also works with parallel --output-sync builds.
ifneq ($(MAKE_TERMOUT),)
ifeq ($(strip $(NO_COLOR)$(filter dumb,$(TERM))),)
cyan := \033[1;96m
green := \033[1;92m
reset := \033[0m
endif
endif

started := $(shell date +%s.%N)
kernel_version := $(shell sed -n 's/^#define CZK_VERSION[[:space:]]*"\([A-Za-z0-9._+-]*\)"$$/\1/p' include/kernel/version.h)
banner = @printf '\n  $(cyan)CRUZEIRO KERNEL$(reset)  %s  [%s]\n\n' '$(kernel_version)' '$(ARCH)'
step = @printf '  $(cyan)%-9s$(reset) %s\n' '$(1)' '$(2)' &&

# The summary belongs to the completed goal, not the last parallel job.
define finish
@set -e; for file in $(1); do \
	bytes=$$(wc -c < "$$file") || exit 1; \
	LC_ALL=C awk -v name="$$file" -v b="$$bytes" \
	  'BEGIN { printf "  $(cyan)%-9s$(reset) %-30s %8.1f KiB\n", "SIZE", name, b/1024 }'; \
done; \
LC_ALL=C awk -v start="$(started)" -v end="$$(date +%s.%N)" \
  'BEGIN { printf "\n  $(green)OK$(reset)        %s  (%.2f s)\n\n", "$(2)", end-start }'
endef
endif
endif

# Order-only prerequisite: print once even with -j, never invalidate objects.
.PHONY: build-banner
build-banner:
	$(banner)
