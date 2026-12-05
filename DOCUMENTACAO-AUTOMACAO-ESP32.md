# Automação ESP32 com programação semanal

Projeto de Fabio e Dinho para controlar uma carga com ESP32 pelo celular ou computador, de qualquer lugar.

## O que faz

- Liga e desliga manualmente com um único botão.
- Programa horários separados para cada dia da semana.
- Aceita até 4 períodos por dia.
- Trabalha com hora, minuto e segundo, ideal para alimentador.
- Salva a programação no ESP32 e executa mesmo sem internet, depois de acertar a hora e enquanto a placa estiver energizada.
- Pode acionar LED, relé, irrigação, alimentador, bomba, iluminação e outras cargas compatíveis.

## Arquivos

- `led.html`: página de controle e programação.
- `esp32_led_mqtt.ino`: código para gravar no ESP32.
- `projetos.html`: página de apresentação do projeto.

## Como usar

1. Abra `esp32_led_mqtt.ino` na Arduino IDE.
2. Instale o suporte à placa ESP32 e a biblioteca PubSubClient.
3. Troque `SEU_WIFI` e `SUA_SENHA` pelos dados da sua rede. Não publique sua senha no GitHub.
4. Grave o código no ESP32.
5. Abra a página de controle e use o botão ou salve a programação semanal.

## Ligação básica

- LED interno usado no teste: GPIO 2.
- Para uma carga real, use um módulo relé ou driver adequado ao equipamento.
- Nunca ligue carga de rede elétrica diretamente no ESP32. Use isolamento e proteção adequados.

## Relógio sem internet

Depois de sincronizar a hora, o ESP32 executa a programação salva mesmo se a internet cair. Se faltar energia e a placa religar sem internet, ela precisa reconectar uma vez para acertar a hora, a menos que seja usado um módulo RTC DS3231 com bateria.

## Observação de segurança

Esta versão de demonstração usa broker MQTT público. Para vender ou controlar uma carga importante, use broker privado com usuário e senha e um tópico exclusivo para cada cliente.
