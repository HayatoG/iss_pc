# Status (limite: 120 linhas)

Atualizado em 08/12/2026, na branch `launcher/eboot-code-hash`. Regras em [AGENTS.md](../AGENTS.md).

## Arquitetura

**Tier 1 (Type C): loader nativo.** Código x86-64 original do PS4, HLE em `port/src`, GPU em Vulkan
(`port/gpu`, `port/gpu_v2`).

## Medido em 08/12 (Windows 11, Ryzen 7 5700X3D)

| Verificação | Resultado |
|---|---|
| Suíte Python (`unittest discover -s tests`, `.venv-qt`) | 902 testes: 1 falha, 1 erro, 107 pulados. Os dois problemas são anteriores (PARKING) |
| `isa-emulate-test`, `isa-stub-test`, `rwlock-rp-test`, `tsc-clock-test` | passaram |
| `isa-sse4a-test` (CPU real como oráculo) | passou: 2.589.824 conjuntos de operandos; sítios 656 jmp, 129 relocados, 129 int3 |
| `isa-f16c-test` (CPU real como oráculo) | passou: 78.868.960 valores e execuções comparados |
| `test_flex_split.c` (sob demanda e rollback) | 30/30 nos dois modos |
| `test_red_zone.c` | só Linux (não é alvo do CMake no Windows); não rodado |

Os testes em C rodam pelo PowerShell. Com o `timeout` do MSYS2 o processo perde `TMP`/`TEMP` e o
`isa-stub-test` falha sem motivo real.

Build completo (renderer v2, LTO): passou. Não rodado: testes da GPU.

Linha de base ([registro 001](records/001-linha-de-base-1208.md)), RTX 2060, 1366×768, sem limite:
`city-flight` 61,1 FPS, 1% low 10,2; `city-walk` 61,0 FPS, 1% low 12,0. Engasgos de 100–160 ms numa
grade de ~1 s nas cinco execuções.

## Marcos

| Marco | Situação |
|---|---|
| M0 builds fixados e oráculo | builds fixados em `docs/binary-manifest.json`; o hash 1.07 vale para SELF e ELF |
| M1 loader, linker, ISA | testes acima verdes no Windows; no Linux não foi rodado aqui |
| M2 execução repetível | falta comparar estado do jogo entre execuções |
| M3 áudio e pixel | falta referência de um PS4 real |
| M4 controles, saves, opções | falta conferir a chave A/B de cada melhoria |

## Registro

- 08/12: o launcher não reconhecia o 1.07 em dumps como ELF decifrado (comparava o arquivo inteiro; o
  runtime em C já usava só os segmentos). Corrigido com `mod_patches.code_sha256`; conferido nas duas
  cópias locais e em `tests/test_code_hash.py`. Falta conferir com um dump em SELF real.
- 08/12: red zone e sítios INT3 no eboot 1.07 local: 1915 sítios, 3 em INT3 (LZCNT, em `0x72e706`,
  `0x803a718`, `0x803a7b8`), nenhum SSE4A; as funções desses 3 não têm operando `[rsp-k]`. Logo a
  limitação do INT3 no Windows não atinge a red zone neste build.
