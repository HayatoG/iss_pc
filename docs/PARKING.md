# Estacionamento

Uma linha por pista: onde e por quê. Só é trabalhada se bloquear o portão do item atual.

- `test_game_language.test_variable_order_and_empty`: o idioma do Windows (pt_BR) vaza para o teste.
- `tests/test_regressions.py:12`: `parents[3]` quebra em caminho raso como `F:\iss_pc`.
- Árvore local: 1469 arquivos em CRLF com LF no índice (`attr -text`); o git não os mostra como
  modificados até serem tocados. Cuidado ao commitar um arquivo editado.
- `docs/ROADMAP.md`: datado de 15/10; conferir o que a 1.5 já resolveu.
- `port/README.md` e `port/UPSTREAM.md`: ainda descrevem o The Last Guardian.
- `rea-research` não tem arquivo de licença; `AGENTS.md` adapta um template dele.
- `port/src/runtime_pad.c` (marcadores `pad replay started/finished`): saem embaralhados com o log da GPU
  e o benchmark perde a execução. Escrever cada marcador numa única chamada.
- Benchmark no renderer v2: `GPU busy 0.0 ms` e `utilisation 0.0%` mesmo com `ISS_GPU_PROFILE=1`.
- `scripts/benchmark/README.md`: valores de referência de novembro, em outras condições.
