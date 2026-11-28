RTOS ?= 1
QP ?= 0
QP_IMU ?= 0
QP_PRODUCT ?= 0
IMAGE ?= stagecue-stm32-build:local
PYTHON ?= python3

.PHONY: image build clean

image:
	docker build -t $(IMAGE) docker

build: image
	docker run --rm -v "$(CURDIR):/workspace" -w /workspace \
		--user "$(shell id -u):$(shell id -g)" $(IMAGE) \
		make -C firmware all RTOS=$(RTOS) QP=$(QP) QP_IMU=$(QP_IMU) QP_PRODUCT=$(QP_PRODUCT) EXTRA_DEFS="$(EXTRA_DEFS)" $(if $(BUILD_DIR),BUILD_DIR="$(BUILD_DIR)")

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
	$(CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/App \
		firmware/App/i2c_step.c tests/test_i2c_step.c -o firmware/build/test_i2c_step
	./firmware/build/test_i2c_step
	$(CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/App -Ifirmware/Core/Inc \
		firmware/App/journal_store.c tests/test_journal_store.c -o firmware/build/test_journal_store
	./firmware/build/test_journal_store

.PHONY: test-collector
test-collector:
	"$(PYTHON)" -m unittest discover -s tests -p 'test_*.py'

.PHONY: test-qp
test-qp:
	@mkdir -p firmware/build
	$(CC) -std=c11 -Wall -Wextra -Wno-unused-const-variable -pthread \
		-Ifirmware/Middlewares/qpc/ports/posix-qv -Ifirmware/App \
		-Ifirmware/Middlewares/qpc/include -Ifirmware/Core/Inc \
		firmware/Middlewares/qpc/src/qf/*.c \
		firmware/Middlewares/qpc/ports/posix-qv/qf_port.c \
		firmware/Core/Src/stage_inputs.c firmware/App/stage_qp.c \
		tests/test_qp_integration.c -o firmware/build/test_qp_integration
	./firmware/build/test_qp_integration

.PHONY: test-qp-product
test-qp-product:
	@mkdir -p firmware/build
	$(CC) -std=c11 -Wall -Wextra -Wno-unused-const-variable -pthread \
		-DSTAGE_QP_IMU -DSTAGE_QP_PRODUCT \
		-Ifirmware/Middlewares/qpc/ports/posix-qv -Ifirmware/App \
		-Ifirmware/Middlewares/qpc/include -Ifirmware/Core/Inc \
		firmware/Middlewares/qpc/src/qf/*.c \
		firmware/Middlewares/qpc/ports/posix-qv/qf_port.c \
		firmware/Core/Src/stage_inputs.c firmware/App/stage_product.c \
		firmware/App/imu_qp.c firmware/App/journal_qp.c firmware/App/journal_store.c \
		firmware/App/product_metrics.c tests/test_qp_product.c -o firmware/build/test_qp_product
	./firmware/build/test_qp_product
