# 001 — Linha de base de 08/12/2026 e o engasgo periódico

## Condições

Build `099dba8` (código nativo igual ao da `developer` em `558e3f5`), `TLG_RENDERER_V2=1 TLG_LTO=ON
TLG_PGO=off`, renderer v2. Ryzen 7 5700X3D, RTX 2060 6 GB, driver 621.01, Windows 11, tela 1366×768.
Sem limite de FPS, V-Sync desligado, relógio de parede, save `benchmark.zip`, cache de shaders quente.
Pasta de trabalho: `D:\infamous_data\bench-1208` (uma passada de aquecimento antes).

Não comparável com os valores de novembro do `scripts/benchmark/README.md` (29–30 FPS): outras condições.

## Resultados

| Cenário | Execuções | FPS médio | 1% low | p99 | Frames > 50 ms |
|---|---|---|---|---|---|
| `city-flight` | 3 | 61,1 ± 0,3 | 10,2 | 36,4 ms | 29–36 |
| `city-walk` | 2 | 61,1 e 60,8 | 13,3 e 10,7 | 32,7 e 34,6 ms | 23 e 30 |

A 3ª execução do `city-walk` foi perdida: a linha `pad replay finished` saiu embaralhada com uma linha
`NATIVE_COMPUTE` (stdout sem buffer em `probe.c` e `stderr` da GPU no mesmo arquivo), o script não a
reconheceu e estourou os 420 s. O jogo não travou.

## Engasgo periódico

Medido no CSV por frame das cinco execuções:

- 19 a 35 frames de 103 a 159 ms por rota de ~81 s, numa grade de ~1 s (intervalo mais comum: 2,0 s);
- nesses frames `CpIdleNs` vai de 4 ms (mediana normal) a 120 ms: a GPU espera o jogo;
- não coincide com compilação de shader (0 nas rotas).

Suspeita, com apoio mas **não confirmada no jogo**: `output_port` (`port/src/runtime_audio.c`) tenta
reabrir o alto-falante do controle uma vez por segundo na porta de áudio tipo 4, na própria chamada de
áudio do jogo; sem controle, isso chega a `SDL_hid_enumerate(0x054c)` (`port/src/dualsense_bt_sink.h`).
O log mostra a porta tipo 4 aberta e `gamepad=none`. Fora do jogo, 15 chamadas neste PC:

| Chamada | Média | Máximo |
|---|---|---|
| `SDL_hid_enumerate(Sony)` | 188 ms | 203 ms |
| `SDL_GetAudioPlaybackDevices` | 0,01 ms | 0,02 ms |
| `SDL_GetGamepads` | 0,01 ms | 0,04 ms |

Ainda sem explicação: por que o engasgo aparece mais de 2 em 2 s do que de 1 em 1 s.

Teste que decide: `city-flight` com `--env ISS_PAD_SPEAKER_BLUETOOTH=0` (desliga só a parte HID). Os
picos somem → confirmado; ficam → a causa é outra.
