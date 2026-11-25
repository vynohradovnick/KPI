# StageCue

Підказки для оператора демонстраційного стенда. Команда: Виноградов
Ніколай Денисович і Кузьменко Юлія Сергіївна, ІО-з31.

Плата Nucleo-C031C6. Збірка Docker з Ubuntu 24.04; STM32 HAL і Wokwi.

```sh
make build
```

У VS Code відкрийте корінь проєкту та запустіть **Wokwi: Start Simulator**.
Гілка `lab1` містить перевірку UART/LED. Гілка `lab2` опитує
PIR, LDR і MPU-6050 та видає телеметрію через USART2, 115200 8N1.

- [Вимоги та перевірки](docs/PRD.md)
- [Дослідження компонентів](docs/hardware-components.md)
- [Сенсорний стенд і перевірки ЛР2](docs/lab2.md)
- [Режими, журнал і план експериментів ЛР3](docs/lab3.md)
- [Задачі та взаємодія FreeRTOS](docs/rtos-design.md)
- [Порівняння головного циклу та FreeRTOS](docs/comparison.md)
- [Результати ЛР4](docs/lab4-report.md)

Поточна конфігурація збирає FreeRTOS у `firmware/build-rtos`.
Для версії з головним циклом: `make build RTOS=0`, результат у
`firmware/build-lab3`. `make test` перевіряє входи та журнал на хості.
Збірка не замінює запуску сценаріїв і вимірювань.
