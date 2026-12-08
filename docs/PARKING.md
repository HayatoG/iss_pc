# Estacionamento

Uma linha por pista: onde e por quê. Só é trabalhada se bloquear o portão do item atual.

- `isa-sse4a-test` no Windows: `extrq` em modo INT3 deixa a red zone diferente. Suspeita (não
  verificada): o quadro de exceção do Windows cai sobre ela. Falta saber se o jogo tem esses sítios em
  CPUs sem SSE4A (Intel) e se a proteção de red zone os cobre.
- `isa-stub-test` no Windows: `tmpfile()` retorna NULL (`tests/test_isa_stub.c:367`).
- `tsc-clock-test` no Windows: `setenv` não declarado (`tests/test_tsc_clock.c:36`).
- `test_game_language.test_variable_order_and_empty`: o idioma do Windows (pt_BR) vaza para o teste.
- `tests/test_regressions.py:12`: `parents[3]` quebra em caminho raso como `F:\iss_pc`.
- Árvore local: 1469 arquivos em CRLF com LF no índice (`attr -text`); o git não os mostra como
  modificados até serem tocados. Cuidado ao commitar um arquivo editado.
- `docs/ROADMAP.md`: datado de 15/10; conferir o que a 1.5 já resolveu.
- `port/README.md` e `port/UPSTREAM.md`: ainda descrevem o The Last Guardian.
- `rea-research` não tem arquivo de licença; `AGENTS.md` adapta um template dele.
