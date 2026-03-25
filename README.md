# ESP32-S3 Weather Dashboard with LVGL

Projeto em `ESP-IDF` para `ESP32-S3` com:

- display `ST7796` em barramento paralelo `I8080 8-bit`
- touch capacitivo `FT6336U`
- interface gráfica com `LVGL 9`
- conectividade `Wi-Fi`
- consumo de dados web para horário, localização e clima

O repositório foi organizado como uma base real para aplicações HMI conectadas: display e touch em drivers próprios, `LVGL` isolado em módulo dedicado e uma camada separada para serviços online.

## Visão Geral

Este projeto usa o periférico oficial de LCD paralelo da Espressif via `esp_lcd`, em vez de bit-banging manual. O `ST7796` opera em `I8080 8-bit`, com:

- comandos curtos enviados por polling
- blocos de pixels enviados por DMA

O `FT6336U` foi integrado por `I2C` e conectado ao `LVGL` como dispositivo de entrada do tipo `pointer`.

Na camada online, o firmware trabalha com provisionamento local, operação em `STA`, sincronização de horário por `NTP`, geolocalização por rede e consulta de clima atual com mínima e máxima do dia.

## Arquitetura

```text
.
├── CMakeLists.txt
├── partitions.csv
├── sdkconfig
├── README.md
└── main
    ├── CMakeLists.txt
    ├── idf_component.yml
    ├── main.c
    ├── st7796.h
    ├── st7796.c
    ├── ft6336u.h
    ├── ft6336u.c
    ├── lvgl_app.h
    ├── lvgl_app.c
    ├── dashboard_service.h
    ├── dashboard_service.c
    └── st7796_port.h
```

### Papéis dos módulos

- `main/main.c`
  Bootstrap mínimo da aplicação. Inicializa hardware e sobe os módulos principais.
- `main/st7796.c` e `main/st7796.h`
  Driver do display `ST7796` sobre `esp_lcd`.
- `main/ft6336u.c` e `main/ft6336u.h`
  Driver do touch `FT6336U`.
- `main/lvgl_app.c` e `main/lvgl_app.h`
  Runtime do `LVGL`, telas e integração entre LCD, touch e dashboard.
- `main/dashboard_service.c` e `main/dashboard_service.h`
  Camada de rede e serviços web: `Wi-Fi`, `NTP`, geolocalização e clima.
- `main/st7796_port.h`
  Ponto central de configuração de pinos, display, touch, Wi‑Fi e parâmetros do projeto.

## Stack Utilizada

- `ESP32-S3`
- `ESP-IDF 5.5.x`
- `esp_lcd`
- `LVGL 9.5.0`
- `esp_http_client`
- `esp_wifi`
- `esp_netif`
- `esp_event`
- `cJSON`

Dependência externa do `LVGL`:

```yaml
dependencies:
  lvgl/lvgl:
    version: "==9.5.0"
```

Arquivo: [main/idf_component.yml](./main/idf_component.yml)

## Fluxo da Aplicação

### 1. Boot da aplicação

Em `app_main()`, o firmware:

1. valida configuração básica de hardware
2. inicializa o display `ST7796`
3. inicializa o touch `FT6336U`
4. sobe o serviço online
5. inicia a camada `LVGL`

O `main.c` fica propositalmente pequeno. A lógica de interface e a lógica de rede não ficam misturadas no bootstrap.

### 2. Inicialização do display

O módulo do display:

- cria o barramento `I80`
- cria o `panel_io`
- executa reset
- roda a sequência de init do painel
- liga o display
- liga o backlight, quando configurado

### 3. Inicialização do touch

O módulo do touch:

- cria o barramento mestre `I2C`
- adiciona o device `FT6336U`
- inicializa o controlador
- lê os toques e entrega coordenadas já transformadas para a orientação usada no display

### 4. Serviço online

O módulo `dashboard_service`:

- carrega a configuração salva na `NVS`
- sobe uma página HTML local quando necessário
- opera em `SoftAP` para provisionamento
- opera em `STA` quando já existem credenciais válidas
- anuncia o serviço local via `mDNS`
- sincroniza o relógio via `NTP`
- usa cidade/estado configurados ou faz fallback para geolocalização por IP
- consulta clima atual
- consulta temperatura mínima e máxima do dia
- mantém um `snapshot` thread-safe consumido pela UI

### 5. Runtime gráfico

O módulo `lvgl_app`:

- chama `lv_init()`
- cria os buffers de desenho
- registra o callback de flush
- registra o callback de touch
- cria o timer de tick
- cria a task dedicada do `LVGL`
- mostra uma splash screen curta
- faz transição suave para a tela principal do dashboard

## Interface Atual

A interface atual foi pensada como um dashboard conectado com estados bem separados:

- splash screen de inicialização
- tela de configuração/conexão
- transição suave para a tela principal
- card principal com local, hora, data, temperatura atual e faixa mínima/máxima
- card secundário com umidade, vento e coordenadas
- card inferior com estado de conectividade e metadados da sessão

Hoje o foco da UI está em estabilidade e estrutura, não em efeitos pesados.

## Wi‑Fi e Web

Os dados de rede e web são controlados pelo módulo `dashboard_service`.

### Modos de Wi‑Fi

O projeto trabalha com dois modos principais de rede:

- `SoftAP`
  Usado quando ainda não existe uma configuração salva ou quando a conexão em `STA` falha repetidamente.
- `STA`
  Usado quando a placa já possui credenciais válidas e consegue entrar na rede configurada.

Fluxo resumido:

1. a placa inicia
2. tenta carregar a configuração salva da `NVS`
3. se houver `SSID` salvo, entra em `STA`
4. se não houver configuração, ou se a conexão falhar várias vezes, entra em `SoftAP`
5. o usuário acessa a página HTML local, salva os dados e a placa reinicia

### Página HTML de configuração

O firmware embute uma página HTML simples servida por `esp_http_server`.

Essa página permite configurar:

- `SSID`
- `senha do Wi‑Fi`
- `estado`
- `cidade`

Quando a configuração é salva:

- os dados vão para `NVS`
- a placa agenda um reinício curto
- no próximo boot ela tenta operar em `STA`

### Como acessar a página

Em modo de configuração, conecte-se à rede criada pela placa:

- `ESP32S3-Weather-Setup`

Depois, abra no navegador:

- `http://192.168.4.1`
- `http://esp32.local`

Quando a placa já estiver conectada ao Wi‑Fi normal, a página continua ativa no servidor HTTP local. Nessa situação, ela pode ser acessada por:

- IP que a rede entregou para a placa
- `http://esp32.local`

O uso de `mDNS` evita depender apenas do IP atual do roteador.

### Dados obtidos

- estado do `Wi‑Fi`
- horário sincronizado por `NTP`
- localização aproximada
- país e timezone
- temperatura atual
- temperatura mínima do dia
- temperatura máxima do dia
- umidade
- velocidade do vento
- descrição textual do clima

### Regra de origem do clima

O projeto prioriza dois caminhos para definir a origem do clima:

1. `cidade + estado` configurados na página local
2. geolocalização aproximada por IP, quando cidade/estado estiverem ausentes ou não forem encontrados

Isso permite usar a placa em um local fixo configurado pelo usuário ou, na falta disso, continuar operando com base na rede atual.

### Configuração em código

As credenciais de Wi‑Fi não ficam mais hardcoded em `#define`.

Em [st7796_port.h](./main/st7796_port.h), permanecem apenas parâmetros globais da aplicação, como:

- `APP_NTP_SERVER`
- timeouts HTTP
- períodos de atualização

### Observação importante

As integrações web dependem de conectividade real e de serviços externos. Se a rede não estiver disponível, a UI continua operando, mas exibirá estados pendentes ou dados indisponíveis.

## Memória e Armazenamento

Este projeto já foi ajustado pensando em um `ESP32-S3` com:

- `8 MB` de flash
- `2 MB` de PSRAM

### RAM interna

A RAM interna é usada onde o hardware exige baixa latência e compatibilidade com DMA, principalmente no pipeline do display.

O `LVGL` não usa framebuffer completo da tela. Em vez disso, trabalha com buffers parciais.

Com a configuração atual:

- resolução: `320 x 480`
- linhas por bloco: `40`
- formato: `RGB565`

Tamanho de um buffer de render:

```text
320 x 40 x 2 = 25600 bytes
```

Como o `LVGL` usa dois buffers parciais, o custo dessa área fica em torno de `51.2 KB`, em memória apropriada para o flush do display.

### PSRAM

A PSRAM está disponível para aliviar o uso de RAM interna em partes menos críticas. Ela é útil para:

- heap geral do sistema
- estruturas maiores da aplicação
- bibliotecas e buffers que não precisem ficar estritamente em memória DMA interna

Na prática, a PSRAM ajuda bastante no uso combinado de:

- `LVGL`
- `mbedTLS`
- `HTTP client`
- parsing de JSON

### Flash

O projeto foi reconfigurado para refletir o hardware real de `8 MB` de flash.

Arquivo relevante:

- [partitions.csv](./partitions.csv)

Tabela atual:

- `factory`: `6 MB`
- `storage` (`SPIFFS`): `1984 KB`
- `nvs`: `24 KB`
- `phy_init`: `4 KB`

Isso tirou o projeto da condição anterior de partição de app apertada e deixou bastante margem para evolução da UI e da camada online.

## Drivers

### ST7796

O driver do `ST7796` oferece:

- criação do barramento `I80`
- envio de comandos por polling
- envio de pixels por DMA
- controle de reset
- controle de backlight
- rotação, espelhamento e ajustes de janela

APIs centrais em [main/st7796.h](./main/st7796.h):

- `st7796_new()`
- `st7796_reset()`
- `st7796_init()`
- `st7796_set_display_on()`
- `st7796_draw_bitmap_blocking()`
- `st7796_draw_bitmap_async()`
- `st7796_alloc_dma_buffer()`

### FT6336U

O driver do `FT6336U` oferece:

- init via `I2C`
- leitura de registradores
- leitura de toques
- transformação de coordenadas

APIs centrais em [main/ft6336u.h](./main/ft6336u.h):

- `ft6336u_new()`
- `ft6336u_init()`
- `ft6336u_read_touch_data()`
- `ft6336u_set_transform()`

## LVGL

Todo o código específico do `LVGL` fica em [main/lvgl_app.c](./main/lvgl_app.c).

O módulo cuida de:

- criação do display `LVGL`
- buffers parciais
- flush para o `ST7796`
- input device do touch
- task dedicada do `LVGL`
- splash screen
- tela principal do dashboard

Isso mantém o `main.c` limpo e facilita evoluir a interface sem espalhar código gráfico pelo projeto.

## Configuração Central

O arquivo [main/st7796_port.h](./main/st7796_port.h) concentra os principais `#define` do projeto.

### Display

- pinos do barramento `I80`
- resolução
- clock do barramento
- parâmetros de DMA
- orientação
- inversão e ordem de cor

### Touch

- pinos de `INT`, `SDA`, `SCL` e `RST`
- clock do `I2C`
- transformação de coordenadas

### Aplicação

- servidor `NTP`
- timeouts de rede
- períodos de atualização

As credenciais do `Wi‑Fi` e a localização manual ficam persistidas na `NVS`, não em `defines`.

## Build

Com o ambiente do `ESP-IDF` carregado:

```powershell
& 'C:\esp\v5.5.3\export.ps1'
idf.py build
```

Para gravar:

```powershell
idf.py -p COMx flash
```

Para gravar e abrir o monitor:

```powershell
idf.py -p COMx flash monitor
```

## Estado Atual

O projeto já entrega:

- display `ST7796` em `I8080 8-bit`
- touch `FT6336U`
- `LVGL 9`
- splash screen, tela de conexão e dashboard principal
- provisionamento `Wi‑Fi` por página HTML
- modos `SoftAP` e `STA`
- `mDNS` com `esp32.local`
- sincronização de horário
- localização aproximada
- localização manual por cidade/estado
- clima atual
- mínima e máxima do dia
- flash configurada corretamente para `8 MB`

## Próximos Passos Possíveis

- calibração visual de cores do painel
- refino visual da splash e dos cards
- reorganização de estilos em módulo separado
- persistência local de preferências no `SPIFFS` ou `NVS`
- múltiplas telas e navegação
- modo offline com cache de dados
