# Status (limite: 120 linhas)

Atualizado em 08/12/2026, sobre `558e3f5` mais a correção do hash. Regras em [AGENTS.md](../AGENTS.md).

## Arquitetura

**Tier 1 (Type C): loader nativo.** Código x86-64 original do PS4, HLE em `port/src`, GPU em Vulkan
(`port/gpu`, `port/gpu_v2`).

## Medido em 08/12 (Windows 11, Ryzen 7 5700X3D)

| Verificação | Resultado |
|---|---|
| Suíte Python (`unittest discover -s tests`, `.venv-qt`) | 902 testes: 1 falha, 1 erro, 107 pulados. Os dois problemas são anteriores (PARKING) |
| `isa-emulate-test` | passou |
| `isa-f16c-test` (CPU real como oráculo) | passou: 78.868.960 valores e execuções comparados |
| `rwlock-rp-test` | passou |
| `test_flex_split.c` (sob demanda e rollback) | 30/30 nos dois modos |
| `isa-stub-test` | **parou**: `tmpfile()` retornou NULL perto do fim (linha 367) |
| `isa-sse4a-test` | **falhou** 5/5: red zone difere num sítio INT3 (PARKING) |
| `tsc-clock-test` | **não compila** no Windows (`setenv`) |
| `test_red_zone.c` | não compila no Windows (`sys/mman.h`) |

Não rodado: build completo do port, testes da GPU, o jogo.

## Marcos

| Marco | Situação |
|---|---|
| M0 builds fixados e oráculo | builds fixados em `docs/binary-manifest.json`; o hash 1.07 vale para SELF e ELF |
| M1 loader, linker, ISA | **vermelho no Windows** (linhas acima); no Linux não foi rodado aqui |
| M2 execução repetível | falta comparar estado do jogo entre execuções |
| M3 áudio e pixel | falta referência de um PS4 real |
| M4 controles, saves, opções | falta conferir a chave A/B de cada melhoria |

## Registro

- 08/12: o launcher não reconhecia o 1.07 em dumps como ELF decifrado (comparava o arquivo inteiro; o
  runtime em C já usava só os segmentos). Corrigido com `mod_patches.code_sha256`; conferido nas duas
  cópias locais e em `tests/test_code_hash.py`. Falta conferir com um dump em SELF real.
