# Fila

Aprovada pelo dono em 08/12/2026 ("pode seguir trabalhando"), na ordem proposta. Reordene quando quiser.

Os itens 4 a 6 vêm do [ROADMAP](ROADMAP.md), de 15–17/10: conferir se ainda valem antes de começar.

- [x] 1. Entender o eboot local contra `US_107_ELF_SHA256`. Portão: origem explicada e manifesto
      corrigido. Feito: mesma executável sem o segmento de versão; o launcher foi corrigido.
- [x] 2. Rodar os testes de M1 e registrar o resultado. Portão: saída medida no [STATUS](STATUS.md).
- [ ] 3. (aguarda resposta em [QUESTIONS](QUESTIONS.md)) Portão de pixel em 1× para cenas fixas (`frame_diff.py`). Portão: comparação repetível, com a
      origem da referência registrada.
- [ ] 4. Desempenho: leituras da GPU que travam a thread do jogo. Portão: medida A/B no benchmark.
- [ ] 5. Engasgo de compilação de shader. Portão: compilações por janela, medidas A/B.
- [ ] 6. Crash em RX 580 / Polaris no Windows. Portão: reprodução ou relato que confirme a correção.
- [x] 7. M1 verde no Windows. Feito: `isa-sse4a` e `tsc-clock` ajustados; `isa-stub` falhava só no shell.
- [ ] 8. Engasgo periódico de 100–160 ms ([registro 001](records/001-linha-de-base-1208.md)). Portão: A/B
      no `city-flight` que confirme a causa e, depois da correção, que os picos sumam.
