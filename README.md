# StageCue

Підказки для оператора демонстраційного стенда. Команда: Виноградов
Ніколай Денисович і Кузьменко Юлія Сергіївна, ІО-з31.

Плата Nucleo-C031C6. Збірка Docker з Ubuntu 24.04; STM32 HAL і Wokwi.

```sh
git submodule update --init firmware/Middlewares/qpc
make build QP=1 QP_IMU=1 QP_PRODUCT=1 BUILD_DIR=build-tx-irq-basename
python3 tools/prepare_wokwi_hex.py firmware/build-tx-irq-basename/firmware.hex firmware/build-tx-irq-basename/firmware-erased.hex
```

У VS Code відкрийте корінь проєкту та запустіть **Wokwi: Start Simulator**.
Гілка `lab1` містить перевірку UART/LED. Гілка `lab2` опитує
PIR, LDR і MPU-6050 та видає телеметрію через USART2, 115200 8N1.

- [Вимоги та перевірки](docs/PRD.md)
- [Дослідження компонентів](docs/hardware-components.md)
- [Сенсорний стенд і перевірки ЛР2](docs/lab2.md)
- [Режими, журнал і план експериментів ЛР3](docs/lab3.md)
- [Задачі та взаємодія FreeRTOS](docs/rtos-design.md)
- [Порівняння суперциклу, FreeRTOS та QP/C](docs/comparison.md)
- [Результати ЛР4](docs/lab4-report.md)
- [Активні об’єкти та перевірки ЛР5](docs/LAB5.md)

На схемі Wokwi запускається версія ЛР5 із QP/C 8.1.6 (GPL-3.0-or-later) і FreeRTOS 11.1.0. Дві останні сторінки Flash перед початком демонстрації заповнюються байтами 0xFF. Порт USART2 працює на 115200 8N1.

Для версії ЛР4 виконайте `make build RTOS=1`, а для суперциклу ЛР3 — `make build RTOS=0`. Прикладну логіку перевіряє `make test test-qp test-qp-product`.

[Звіт ЛР5](<Reports/Системне_програмування_Лабораторна_робота_5_ІО-з31_Ніколай_Виноградов_Юлія_Кузьменко.pdf>) · [Дані S1–S3 і діагностичних дослідів](docs/metrics/lab5/).

Wokwi завантажує виміряний ELF і HEX із `firmware/measured/`. Щоб перевірити власну збірку, порівняйте обидва файли з результатом у `firmware/build-tx-irq-basename/`. У годинному S2 QP/C повернула 12 зі 181 запису й зупинилася з `qf_port:630`.
