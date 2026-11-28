RTOS ?= 0
IMAGE ?= stagecue-stm32-build:local
PYTHON ?= python3

.PHONY: image build clean

image:
	docker build -t $(IMAGE) docker

build: image
	docker run --rm -v "$(CURDIR):/workspace" -w /workspace \
		--user "$(shell id -u):$(shell id -g)" $(IMAGE) \
		make -C firmware all RTOS=$(RTOS) EXTRA_DEFS="$(EXTRA_DEFS)" $(if $(BUILD_DIR),BUILD_DIR="$(BUILD_DIR)")

clean:
	$(MAKE) -C firmware clean

.PHONY: test
test:
	@mkdir -p firmware/build
	$(CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/Core/Inc \
		firmware/Core/Src/stage_inputs.c tests/test_stage_inputs.c \
		-o firmware/build/test_stage_inputs
	./firmware/build/test_stage_inputs
	$(CC) -std=c11 -Wall -Wextra -Werror -Itests/fakes -Ifirmware/Core/Inc \
		firmware/Core/Src/stage_journal.c tests/test_stage_journal.c \
		-o firmware/build/test_stage_journal
	./firmware/build/test_stage_journal

.PHONY: test-collector
test-collector:
	"$(PYTHON)" -m unittest discover -s tests -p 'test_*.py'
