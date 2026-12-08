# Fila

**PROPOSTA, ainda não aprovada.** Quem ordena é o dono; o agente não trabalha esta fila antes da
aprovação. Para aprovar: reordene como quiser e apague este aviso.

Os itens 1 a 3 montam os portões que o padrão pede. Os itens 4 a 6 vêm do [ROADMAP](ROADMAP.md), de
15–17/10, e podem estar desatualizados depois da 1.5.

- [ ] 1. Entender o eboot local contra `US_107_ELF_SHA256`. Portão: origem do arquivo explicada e
      manifesto corrigido.
- [ ] 2. Rodar os testes de M1 e registrar o resultado. Portão: saída medida no STATUS.
- [ ] 3. Portão de pixel em 1× para cenas fixas (`frame_diff.py`). Portão: comparação repetível, com a
      origem da referência registrada.
- [ ] 4. Desempenho: leituras da GPU que travam a thread do jogo. Portão: medida A/B no benchmark.
- [ ] 5. Engasgo de compilação de shader. Portão: compilações por janela, medidas A/B.
- [ ] 6. Crash em RX 580 / Polaris no Windows. Portão: reprodução ou relato que confirme a correção.
