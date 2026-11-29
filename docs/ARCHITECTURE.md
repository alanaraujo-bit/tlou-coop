# Arquitetura e notas de engenharia reversa

🇺🇸 [English version](ARCHITECTURE.en.md)

Tudo aqui vale para **The Last of Us Part I PC v1.1.3, build 3817329** (`tlou-i.exe`). Os offsets mudam com atualizações do jogo: os padrões de `patterns.hpp` são resolvidos em tempo de execução, mas os RVAs fixos listados abaixo não.

## Visão geral

```
tlou-i.exe
 └─ winmm.dll (Ultimate ASI Loader) ─ carrega ─ T1X.Coop.asi
      ├─ dllmain.cpp / code_caves.cpp / dmenu.cpp   ← base T1X.DebugFeatures (menu de debug, ponteiro do jogador, texto na tela)
      └─ coop.cpp                                    ← tudo do co-op
           ├─ entrada:   hook de XInput (controle virtual), hook de GetForegroundWindow (foco), ajustes de raw input
           ├─ rastreio:  ponteiro do jogador, slot do registro da companheira, varredura do heap de atores
           ├─ fantoche: movimento via npc-move-to (modo 1) / escrita do locator + gate da IA (modo 0)
           ├─ rede:      StatePacket v4 por UDP, validações, linha de status no HUD
           ├─ nativas:   lookups no script manager, fila de tarefas na thread do jogo
           └─ controle:  protocolo de texto em UDP 127.0.0.1:47600 para as ferramentas
```

**Regra de ouro:** o mod nunca pode gerar uma violação de acesso. O crash reporter do jogo captura falhas SEH antes de qualquer `__except` do mod, então toda leitura da memória do jogo passa por `ReadProcessMemory`/`WriteProcessMemory` no próprio processo (`SafeRead`), que falha sem derrubar nada.

**Segunda regra:** tudo que mexe no script manager ou chama nativas roda na thread do jogo. `Tick()` roda dentro da leitura de `XInputGetState(0)` que o jogo faz a cada frame; comandos de controle que precisam da thread do jogo entram numa fila (`RunOnGameThread`) e são respondidos de dentro do `Tick()`.

## Entrada sem roubar o foco

- `XInputGetState` / `XInputGetCapabilities` / `XInputGetStateEx` são importados **por ordinal** (2 / 4 / 100) de `XINPUT1_4.dll`; as entradas da IAT são substituídas. Um controle virtual 0 é reportado como conectado, para o jogo continuar lendo.
- O jogo ignora a entrada quando acha que está sem foco. `GetForegroundWindow` é interceptado para retornar a janela do jogo, então as ferramentas (e os toques automáticos do companion no menu de debug) funcionam com a pessoa usando outro monitor.
- Teclado injetado é ignorado pelo jogo; tudo é feito pelo controle virtual.

## Rastreando personagens

| O quê | Como |
|---|---|
| Jogador | Hook no resolvedor de handles (padrão `PlayerPtr`, `cmp [rcx+0x98],edx`) guarda o objeto do jogador. |
| Locator | `+0x1b0` posição (float3), `+0x1c0` quaternion de rotação. BoundFrame em `+0x180` (0x50 bytes). |
| Id do processo | `+0x98` |
| Agachado | `+0x4a38` (1 quando agachado) — também a nativa `player-is-crouched?` |
| Classe da companheira | vtable da Ellie (buddy) RVA `0x2cf7248` |
| `Npc::Update` | RVA `0x140c1e8` (bloqueada para a companheira no fantoche modo 0) |
| `Buddy::Init` | RVA `0x146d2cc` |
| Objeto de debug da engine | getter RVA `0x3dd86c(0,0)`; `+0x3f2f` liga os overlays de debug (o menu de dev precisa dele = 1) |

Os personagens **mudam de endereço na memória** (a engine compacta o heap de atores). O handle estável é o registro de processo da engine: um slot que guarda o ponteiro atual do objeto duas vezes (`slot`, `slot+8`), com um cabeçalho em `slot-0x40` cujo byte mais alto é `0x7f` (o qword em `-0x38` varia). `FindEllieSlot()` varre o heap de atores atrás desses pares apontando pra um objeto com a vtable da companheira; `EllieAddr()` desreferencia e valida a cada frame. Depois que o jogador reespawna (por exemplo como Ellie), ele pode ir pra outra alocação, então o mod guarda a alocação do heap de atores antes do respawn e, se precisar, faz uma varredura completa.

## Jogando de Ellie

O caminho do próprio jogo para a Ellie jogável é um respawn com troca de visual:

1. Pré-carregar os pacotes da Ellie jogável (`t1x-ellie-skel`, `t1x-anim-ellie-player`, …) com `LoadActorByName`.
2. Trocar o look id do jogador por `t1x-ellie-costume-01` (hook do `ReadCurrentLookID`).
3. Chamar a nativa `spawn-player` — **só com o jogo pausado** (menu de debug aberto). Um respawn sem pausa crasha dentro da atualização da câmera / do HUD de "olhar para".

`Role = companion` faz isso sozinho ~8 s depois de uma fase carregar.

## Fantoche

- **Modo 1 (padrão):** a IA fica ligada. A cada 250 ms o mod chama `npc-move-to(npc, BoundFrame*, velocidade, int, símbolo, bool, bool, símbolo)` em direção à posição remota. O índice de velocidade segue a velocidade do jogador remoto (0 ≈ 1,2 m/s andando, 1 ≈ 1,6 m/s, 2 ≈ 2,3 m/s correndo). Distância > 8 m teleporta escrevendo o locator.
- **Modo 0:** `Npc::Update` é pulada para a companheira (gate em `rcx == companheira`) e o locator é escrito a cada frame. A animação ainda reage ao movimento, mas ela não navega nem reage.

Um BoundFrame em espaço de mundo é `{0x7fcccccc, 0x7fcccccc, …, +0x2c = 1.0f, +0x30 = posição, +0x40 = quaternion}`.

## Nativas de script

`ScriptManager_LookupClass(SID(nome), 0)` devolve uma entrada cujo `+8` é uma nativa `void fn(uint64_t* ret, uint32_t argc, uint64_t* argv)`. Os argumentos são slots de 8 bytes: SIDs (`StringId64`), inteiros, floats nos 32 bits baixos, ou ponteiros. As úteis encontradas até agora:

| Nativa | Notas |
|---|---|
| `spawn-player` | `(ret, 2, &0, &0)`; só pausado |
| `npc-move-to` | ver fantoche; retorna 1 se deu certo |
| `npc-set-demeanor` | `(npc, índiceDoDemeanor, force)` — a Ellie tem 6 demeanors; nenhum é um agachar confirmado |
| `get-player-health` | retorna um inteiro |
| `player-is-crouched?`, `character-is-crouched?` | a segunda nunca reporta a companheira como agachada |
| `task-get-current-symbol` | SID da tarefa atual |
| ⚠️ `get-player-max-health` | crashou quando chamada sem argumentos |
| `task-play-debug!` | retorna 1 mas não faz nada no jogo |

O comando de controle `call` roda qualquer nativa: `call npc-move-to s:ellie p:x,y,z i:1 i:0 s:none i:0 i:0 i:0`. Ligue o console de debug da engine (`bShowDebugConsole = true`) pra ver os erros de script em `T1X.Coop.console.log` — foi assim que as listas de argumentos foram descobertas.

## Rede

`StatePacket` (empacotado, 96 bytes): `magic 'TLCO'`, `version 4`, `kind`, `seq`, `pos[3]`, `rot[4]`, `flags` (bit0 agachado), `task[48]` (só exibição, sanitizado), `health`. Validações na recepção: tamanho exato, IP de origem == parceiro configurado, magic, versão, posição finita e plausível, quaternion unitário. A sequência mais nova vale; o estado expira em 500 ms.

## Protocolo de controle (ferramentas)

Texto em UDP `127.0.0.1:47600` (só loopback). Principais comandos:

| Comando | |
|---|---|
| `ping`, `pos`, `base` | checagens |
| `pad <botõesHex> lx ly rx ry lt rt ms` | controle virtual |
| `ellie find` / `ellie` | localizar / mostrar a companheira |
| `net start <ip> <porta> [portaLocal]`, `net` | rede |
| `puppet [0|1] [crouch on|off]` | modo do fantoche |
| `rec start|stop|save <n>`, `play <n> [loop]` | gravar/reproduzir o jogador local |
| `becomeellie`, `become <look>` | reespawnar como Ellie (em sequência, pausado) |
| `call <nativa> args…`, `native? <nomes…>` | nativas |
| `devflags [offHex valor]` | ler/ligar os flags de debug da engine (`devflags 3f2f 0` = tela limpa) |
| `readf/readq/writef/writeq`, `snap/diff`, `tri`, `refs`, `findnear`, `vtfunc`, `chars`, `qfind` | pesquisa de memória |
| `label <texto>` | texto grande na tela |

## Ferramentas (`tools/`)

- `coopctl.ps1` — manda um comando de controle. `pad.ps1` — macros de controle. `restart-game.ps1`, `play-task.ps1` — ciclo de desenvolvimento.
- `fakepeer.ps1` — reproduz uma gravação como se fosse um segundo PC, por UDP de verdade (`net start 127.0.0.1 47601 47602` no lado do jogo). `-Static x,y,z`, `-Health`, `-Task` pra montar cenas.
- `cleanshot.ps1` — captura em resolução cheia sem overlays de debug. `capture-burst.ps1` — quadros pra GIFs.
- `re/` — `disasm.py`, `strxref.py`, `dispxref.py`, `vtfind.py`, `memscan.py`, scripts headless do Ghidra e `decomp.ps1` (o stdin **precisa** vir de um arquivo, senão a JVM morre quando o decompilador inicia).

## Problemas em aberto

1. **Agachar/mirar da companheira.** A flag de agachado do parceiro chega pela rede; a NPC não agacha sob comando. Pistas: a lógica de furtividade da buddy só imita o agachar do jogador em encontros; uma pessoa viu ela agachar uma vez andando sob uma das variantes de símbolo do `npc-move-to` (não confirmado qual).
2. **Modelo do Joel no fantoche.** Forçar o visual do Joel na buddy feminina faz o spawn dela falhar (esqueleto/arquétipo incompatível). Precisa de um arquétipo de buddy masculino spawnado na fase.
3. **Mundo compartilhado.** Inimigos, mortes/checkpoints e itens ainda são separados em cada PC.
