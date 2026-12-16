# Build trees live in $(BUILD_ROOT)/<config>: build/release on the host, /ct/build/release in
# the container, where compose points BUILD_ROOT at the build volume. BUILD_TYPE is the CMake
# spelling and the knob; the directory name is its lowercase form.
BUILD_TYPE ?= Release
CONFIG     ?= $(shell printf '%s' '$(BUILD_TYPE)' | tr '[:upper:]' '[:lower:]')
BUILD_ROOT ?= build
BUILD      := $(BUILD_ROOT)/$(CONFIG)

.PHONY: install
install:
	bash cmd/install $(CONFIG)

.PHONY: build
build: install
	bash cmd/build $(CONFIG)

.PHONY: dev
dev:
	docker compose exec vst3-dev zsh

JOBS ?= $(shell nproc)

.PHONY: full
full:
	git submodule update --init --recursive
	cmake -G Ninja -S . -B $(BUILD) -DCMAKE_BUILD_TYPE=$(BUILD_TYPE)
	cmake --build $(BUILD) -j $(JOBS)
	ctest --test-dir $(BUILD) --output-on-failure

# The two run sets of AGENTS §9 — case names filter, never target names, and the `:` is the
# marker at the end of a long prefix. No `build` prerequisite on purpose: an ALSA-less host
# cannot build everything, and its workflow (§11) builds narrow targets, then runs these.
.PHONY: test
test:
	ctest --test-dir $(BUILD) -E "OfflineRender|long:" --output-on-failure

.PHONY: test-long
test-long:
	ctest --test-dir $(BUILD) -R "OfflineRender|long:" --output-on-failure

# The cost benchmark (tools/AGENTS.md), not in CTest; bare runs the quick sweep with `D-041`
# verdicts, ARGS picks a mode: `make bench ARGS="row 25"`, "stages", "spectra".
ARGS ?=
.PHONY: bench
bench:
	cmake --build $(BUILD) --target CpuBaseline -j $(JOBS)
	$(BUILD)/tools/CpuBaseline $(ARGS)
