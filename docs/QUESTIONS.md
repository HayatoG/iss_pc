# Perguntas para o dono

1. Aprova (ou reordena) a [fila](QUEUE.md)?
2. O eboot da pasta configurada no launcher e o da outra cópia local do dump são idênticos
   (SHA-256 `45b7cc97…`) e têm o layout do 1.07, mas não batem com `US_107_ELF_SHA256` (`b3afd173…`).
   Ele foi modificado ou vem de outro dump? O `param.sfo` dessa outra cópia é o 1.00.
   Hipótese não verificada: o pino foi calculado de outro formato de dump (SELF desembrulhado contra ELF
   já decifrado), o que muda o hash sem mudar o código.
