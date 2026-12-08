# Status (limite: 120 linhas)

Atualizado em 08/12/2026. Regras em [AGENTS.md](../AGENTS.md).

## Arquitetura

**Tier 1 (Type C): loader nativo.** Código x86-64 original do PS4, HLE em `port/src`, GPU em Vulkan
(`port/gpu`, `port/gpu_v2`). Adotada em 08/12/2026 com o padrão do `rea-research`.

## Marcos

Levantamento inicial: só a existência dos arquivos foi vista. **Nenhum teste foi executado nesta
adoção**, então nenhum marco está declarado como cumprido.

| Marco | O que existe no repo | O que falta conferir ou fazer |
|---|---|---|
| M0 builds fixados e oráculo | `docs/binary-manifest.json`, listas de `art/` em `port/tools/verify` | o eboot local não bate com o pino `US_107_ELF_SHA256` (ver QUESTIONS) |
| M1 loader, linker, ISA | `test_prepare.py`, `test_isa_rewrite.py`, `test_isa_*.c`, `test_red_zone.*` | rodar; confirmar quais comparam com CPU real |
| M2 execução repetível | benchmark do launcher (`scripts/benchmark`), `test_runtime.c` | comparar estado do jogo entre execuções |
| M3 áudio e pixel | `shader_replay.cpp`, `scripts/frame_diff.py` | referência de um PS4 real para comparar |
| M4 controles, saves, opções | launcher, testes de save e de configurações | conferir chave A/B de cada melhoria |

## Incógnitas abertas

1. SHA-256 do eboot local (`45b7cc97…`) difere do ELF 1.07 dos EUA fixado no código (`b3afd173…`).
