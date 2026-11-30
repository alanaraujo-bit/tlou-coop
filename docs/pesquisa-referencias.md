# Pesquisa de referências para o co-op online (resumo)

Data: 2026-11-30. Alvo: `tlou-i.exe` v1.1.3.0, build 3817329. Pesquisa feita por um agente em paralelo sobre os repositórios clonados em `C:\Research\tlou-coop-refs\` (fora deste repo). As referências servem só como conhecimento: `tlou2-coop` não tem licença; TiltedEvolution, Nitrox e Twelve-Weeks são GPL-3; coop-anything, NdGameSdk, w1z-menu e TLOU-Plugin-Loader são MIT. Nenhum código delas foi copiado.

Os RVAs abaixo vieram de análise estática do exe (xref de strings de assert/profiling via `.pdata`) e estão marcados como **não testados em jogo** até serem validados aqui.

## Referências e relevância

| Referência | Licença | Relevância | O que trouxe |
|---|---|---|---|
| Awperati/tlou2-coop | sem licença | Alta | Segundo `Player` real com índice 1 no TLOU2 (mesma família de engine): hook em `Player::Active::Update`, câmera 1 sem controlador vivo, guardas de câmera/mira, estado global compartilhado (pilha de comandos, probes de pulo), matar o P2 antes de cargas |
| w1zr/w1z-menu | MIT | Alta | Localização por rótulo do dev menu; padrões TLOU1 1.1.4 (batem no 1.1.3): resolvedor de look (`kLookResolve`), carga de pacotes, `GameRestartCheckpoint` |
| VIPO777/NdGameSdk | MIT | Alta | ~160 padrões T1X (150 batem uma vez no nosso exe); `ScriptManagerGlobals+0x298` = tabela de todas as nativas |
| kelliex3/Twelve-Weeks | GPL-3 | Média/alta | Spawn/kill só em `ProcessMgr::CompactProcessMemory`; injeção de botões em `Pad+0x528`; replicação de animação por `AnimCmdList`; checar se a nativa é código antes de chamar |
| mwith77/TLOU-Plugin-Loader | MIT | Média | Achar funções pela string de profiling referenciada por uma única função |
| tiltedphoques/TiltedEvolution | GPL-3 | Média/alta | Interpolação com relógio de playback adaptativo, ownership com epoch, ações discretas confiáveis no mesmo tick, só o dono da vítima aplica dano |
| SubnauticaNitrox/Nitrox | GPL-3 | Média | Locks de simulação, join com snapshot inicial, supressão de eco, canais confiável/não confiável |
| cranebeaker/coop-anything | MIT | Média | Playbook: "vez do P2" (trocar o singleton do jogador e restaurar), dumps dos dois lados para achar a primeira divergência |
| Nexus TLOU2 #896 / TLOU1 #279 | sem código | Prova de conceito | Split screen com câmera/HUD do P2 na engine ND; buddies extras persistentes estáveis no TLOU1 1.1.x |

## Funções do nosso exe achadas por string (build 3817329, não testadas)

| Função | RVA |
|---|---|
| `GameRestartCheckpoint(bool,bool)` | `0x1cc3d90` |
| `GameLoopUpdate` | `0x11d7ba8` |
| `Player::Active::Update` | `0x180c584` |
| `Player::Init(const ProcessSpawnInfo&)` | `0x1a9b8a0` |
| `TrySpawnPlayerAtContinue(int, const DC::Continue&, …)` | `0x1aaed10` (a nativa `spawn-player` passa `int = 0`) |
| `GetGlobalPlayerIndex(handle)` | `0x1a94d3c` (tabela global de 2 Players `{ptr,id}` em `0x5ebeae0`) |
| `Process::SetUserIdInternal` | `0x1ef2a6c` |
| `CameraManager::GetGlobal(int)` | `0x5f7490` (idx < 2) |
| `CameraControlStrafe::UpdateCameraAssist` | `0x16af75c` |
| `ActionCommandManager::GroupStack::Pop` | `0x2060cf8` |
| `ProcessMgr::CompactProcessMemory` | `0x1f4fa84` |
| `GameTaskGraphMgr::Update` | `0x5ebea0` |
| flag do dev menu "Enable Joypad w/o Focus (for PC)" | `0x82ecbaa` |

## As 10 ações de maior valor

1. Spawnar o segundo Joel como **jogador 1** (`TrySpawnPlayerAtContinue` com `edx` 0→1; guardar `SetUserIdInternal`). Antes, ler a tabela `0x5ebeae0` com os dois Joels vivos.
2. Hook por jogador em `Player::Active::Update`, setando o índice do jogador só durante o update do P2.
3. Guardas de câmera e mira para o P2 (`UpdateCameraAssist`, direção do retículo e raio de mira respondidos com a mira remota).
4. Matar o segundo Joel antes de todo load/restart/tarefa; recriar com o nível quieto, em `CompactProcessMemory`.
5. Resolver endereços por string de profiling e padrões do NdGameSdk, com prólogo verificado.
6. Patch de código com as outras threads suspensas e conferindo RIP.
7. Guardar o estado global compartilhado no update do P2 (pilha de comandos, probes de pulo).
8. Rede: `sessionId` + tick no header, canal confiável mínimo para eventos, buffer de interpolação.
9. Enumerar todas as nativas por `ScriptManagerGlobals+0x298`, checando se é código.
10. Entrada sem foco pela flag da engine, com pad neutro como fallback do P2.
