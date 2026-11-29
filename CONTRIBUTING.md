# Contribuindo com o TLOU Co-op

🇺🇸 [English version](CONTRIBUTING.en.md)

Valeu por querer ajudar! Este é um projeto da comunidade com muita engenharia reversa, então todo tipo de ajuda conta: testar com um amigo, notas de pesquisa, código, documentação e prints.

## Boas primeiras contribuições

- **Teste com um amigo** e abra uma issue contando o que funcionou, o que não funcionou, como vocês se conectaram (rede local / Tailscale / ZeroTier / Radmin) e o `T1X.Coop.log` dos dois PCs.
- **Pegue um problema em aberto** do [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md#problemas-em-aberto) — agachar/mirar da companheira é o mais procurado.
- **Mapeie mais nativas**: descubra listas de argumentos com o console de debug e adicione na tabela do documento de arquitetura.

## Regras básicas

1. **O mod nunca pode gerar falha.** Leia/escreva a memória do jogo só com `SafeRead` / `WriteProcessMemory`; o crash reporter do jogo roda antes de qualquer `__except`.
2. **Nativas de script e o script manager rodam na thread do jogo** (`Tick()` / `RunOnGameThread`).
3. **Fronteira de confiança:** tudo que vem da rede é não confiável — valide tamanho, origem e valores como o `PeerRecvThread` faz.
4. **Nada de assets ou código do jogo** no repositório, e nenhuma ajuda com pirataria. É preciso ter uma cópia legítima do jogo.
5. Mudanças pequenas e focadas; explique o *porquê* no PR, com evidências (linhas de log, prints, antes/depois).

## Ambiente de desenvolvimento

Veja **Compilando** no [README](README.md#compilando). Clone com `--recursive` (o inipp é um submódulo). As ferramentas assumem que o repositório está dentro da pasta do jogo, ou que `$env:TLOU_DIR` aponta pra ela.

Mensagens de commit: uma linha curta no imperativo, depois os detalhes.
