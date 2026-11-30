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

## Agachar da companheira

O controlador de *demeanor* da NPC fica em `npc+0x1d18 → [+8] → [0]` (vtable RVA `0x30b1f30`). A vfunc `0x218` é `SetDemeanor(idx)`: guarda o índice em `+0x78` (a menos que o byte `+0x8e` esteja ligado). O código de áudio da NPC trata o **demeanor 3 como agachado** (som `npc-crouch`), e na tela ela agacha mesmo. A IA da buddy pede o próprio demeanor a cada quadro, então o mod intercepta `SetDemeanor` (RVA `0x150cbb4`) e troca o índice por 3 enquanto o parceiro está agachado; quando ele levanta (ou some), o override sai e a IA volta a decidir. Comando: `dem <0-5|off>`.

## Censo de NPCs

Todo personagem tem um registro de processo (par de ponteiros iguais + cabeçalho `0x7f…` em `slot-0x40`). O censo varre o heap de atores atrás desses pares e fica com os objetos cujo `+0x1d18` aponta para um controlador com vtable `0x3092bf8` (classe de controlador de NPC). O nome de script de cada NPC vem da vfunc `0x28` (ex.: `ellie`, `npc-huse-fist-1`) — os nomes saem dos spawners, então são iguais nos dois PCs. Roda numa thread a cada 2 s; os nomes são resolvidos na thread do jogo. A companheira é achada pelo nome, o que funciona mesmo quando a classe dela muda de capítulo. Comando: `npcs`.

## Mundo compartilhado (v1)

- **Host** (10 Hz): manda todos os NPCs (menos a companheira) — SID do nome, posição, rotação, vida (`get-character-health`), flag de morto. Pacote `kind 2`, até 32 entradas de 40 bytes.
- **Companion**: para cada entrada acha o NPC local com o mesmo nome. Host morto → `npc-kill`. Vida local maior → `set-object-health(npc, float)`. Vida local menor (o companion bateu) → manda relatório `kind 3` (SID, vida, morto) e espera o host confirmar. Derivou mais de 3 m → escreve o locator.
- **Host** aplica os relatórios: `npc-kill` ou `set-object-health` se a vida reportada for menor.

Comandos: `world [on|off] [host|companion] [follow|nofollow] [death|nodeath]`. Ferramenta: `tools/fakeworld.ps1` faz o papel do outro PC.

## Tarefas e regras de sessão

- O gerenciador de tarefas (RVA `0x471ce10`) tem um hash de módulos; módulo `[[+8]]` → tabela ordenada `{count, keys*, values*}` de grupos; grupo `[+0x28]` → mesma tabela de nós; nó `+0` nome, `+8` chave, `+0x28` símbolo da tarefa (= `SID("<capítulo>-<nome>")`, o mesmo de `task-get-current-symbol`).
- `task-play-debug!(grupo, chave, continue)` carrega qualquer tarefa (é o que o menu Play Task faz). Comando: `taskfind <sid> [list]`.
- **Seguir o host:** se o companion fica 15 s num trecho diferente do host, acha o nó do trecho do host e chama `task-play-debug!`.
- **Morte compartilhada:** o pacote de estado leva a flag `bit1 = morto`. Quando o parceiro cai, o outro chama `RestartCheckpointInternal(0,0)` (funciona sem pausa).
- Depois de disparar um recarregamento, o mod fica 10 s sem chamar nativas nem mexer em NPCs, até existir um jogador novo.
## Dois Joels (segundo jogador real) — experimental

Ideia: em vez de uma NPC, o parceiro controla um **segundo objeto Player** de verdade.

- **Criar:** `spawn-player` mata o jogador atual (chamada em RVA `0x19dc172`) antes de criar o novo; o mod pula essa chamada durante o spawn (`become2`). Os dois Players ficam vivos e animados, sem pausa. O registro de processo do jogador passa para o objeto novo; o antigo vira o segundo Joel (identificado pelo id em `+0x98`, que sobrevive à realocação).
- **Entrada separada:** o XInput passa por `ProcessPad(dispositivo, Pad)` (RVA `0x21fc748`); `JoypadInput_XInput::Update` (RVA `0x21fc45c`) elege o dispositivo ativo e o backend processa ele no `PA` (RVA `0x81e6f10`, 0x540 bytes). `UpdateJoypad(joy, pad, idx)` (RVA `0x2026478`) alimenta os joypads em `J+0x540+k*0x2430` (`J = [RVA 0x6426188]`). Cada Player escolhe o joypad pelo inteiro em `Player+0x554c` (2 = jogabilidade). O mod processa o controle 1 num buffer próprio, alimenta o joypad `k=4` com ele e aponta o segundo Joel para `k=4` (hook por quadro do Player, slot `0x80`, RVA `0x180aca0`). Verificado: cada controle move só o seu Joel; agachar separado.
- **Rede:** pacote `kind 4` = `PA` do dispositivo ativo (controle **ou** teclado) + yaw da câmera. Quem recebe gira o analógico esquerdo para o próprio referencial de câmera, alimenta o joypad do segundo Joel e corrige a posição dele pela posição real do parceiro se derivar mais de 2 m. `SecondPlayer = joel` no `.ini` cria o segundo Joel ~8 s depois de cada carregamento. Teste: `tools/fakejoel.ps1` grava os pacotes do jogo e devolve como parceiro — o segundo Joel refaz o trajeto.
- **Correção de deriva por direção:** teleportar um Player sem registro de processo crasha e escrever o locator não segura (o controlador puxa de volta). Por isso, quando o segundo Joel se afasta mais de 0,75 m da posição real do parceiro, o mod soma no analógico dele um vetor apontando pro alvo (sinais calibrados: `joel2 steer -1 -1`). O analógico remoto é girado por `R(yaw_local − yaw_remoto)`; validado com a câmera girada ~87°.
- **Vida:** o segundo Joel nunca morre localmente (componente de vida em `Player+0x708`: vfunc `0xb8` lê, `0x58` grava; mantido no máximo).
- **Mira:** o zoom da câmera local e o arrasto de ~30 m vinham de `Player::GunMove::UpdateCamera` (RVA `0x18d67fc`) rodando para o segundo Joel com índice de jogador 0 (`Player+0x5d18`, igual nos dois). O mod pula essa função para ele: agora ele mira de verdade sem mexer na câmera local. Forçar `Player+0x5d18 = 1` crasha (tabelas por jogador do índice 1 não inicializadas). Spawnar como jogador 1 (`become2 idx1`) não funciona: o `edx` de `TrySpawnPlayerAtContinue` não é o índice do jogador e esse caminho exige um `DC::Continue`.
- **Tiro (pacote v6):** o tiro usa o raio da retícula do próprio Player, `GetReticleRay` (RVA `0x199b9bc`, `*(rcx) = Player`; saída `+0` válido, `+0x10` origem, `+0x20` direção). O mod amostra esse raio quando o Joel local mira e manda no pacote `kind 4` (origem + direção, zero = sem mira), junto com o contador de tiros reais. No Joel 2 o raio é trocado pelo do parceiro e o auto-aim (`PlayerAimController::GetAutoAimPoint` RVA `0x181752c`) é desligado. R2 replicado não chega à fila de tiro dele (um R2 injetado também não dispara o Joel local: o comando `fire-press` não fecha), então o tiro vai por evento: um stub em bytes no montador do raio da arma (RVA `0x1db86a0`, 8 argumentos, `rdx` = Player) conta os tiros de todo Player menos o Joel 2; quem recebe chama o enfileirador `PlayerFireController` slot `+0x48` (RVA `0x18bd4b0`, `(pfc, 0)`, como a nativa `player-fire-weapon-at-reticle`) no controlador do Joel 2 (`Player+0x30a0`) para cada tiro novo. Verificado com `fakejoel.ps1`: 2 tiros gravados → Joel 2 dispara 2 vezes com o raio remoto, munição local intacta. O R2 continua removido do controle replicado. **Dano:** cada PC simula os tiros dos dois Joels; os relatórios de vida são valores absolutos e o host aplica só o menor, então não há contagem em dobro (pode haver acerto "fantasma" se as simulações divergirem). Pose do tronco do Joel 2 e espingarda (locator `FireArgs+0x130` = câmera local) ainda não usam a câmera remota.
- **Ciclo de vida (em aberto):** o segundo Joel sobrevive a restart de checkpoint e a pulo de tarefa (fica na posição antiga). Matar ele (`0x1ef1830`, mesmo no ponto seguro `CompactProcessMemory` RVA `0x1f4fa84`) crasha dentro de `CameraControlStrafe::UpdateCameraAssist`: sem registro de processo, ele não sai das listas internas. Trocar o registro do jogador entre os objetos também crasha.
- **Registro de crash:** um handler de exceção de primeira chance grava a pilha desenrolada de violações de acesso em `T1X.Coop.crash.txt`.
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
| ⚠️ `npc-draw-firearm` | crasha (é um stub de script compartilhado com `npc-draw-long-gun`) |
| `npc-give-weapon` | `(npc, arma, int, bool)`; a pistola do jogador é `t1x-pistol-9mm`; a Ellie começa com `t1x-switchblade` |
| `get-character-health`, `set-object-health`, `npc-kill` | vida (int), vida (float), matar — usadas no mundo compartilhado |
| `task-play-debug!` | `(grupo, chave, continue)` — ver Tarefas |
| `task-play-debug!` | retorna 1 mas não faz nada no jogo |

O comando de controle `call` roda qualquer nativa: `call npc-move-to s:ellie p:x,y,z i:1 i:0 s:none i:0 i:0 i:0`. Ligue o console de debug da engine (`bShowDebugConsole = true`) pra ver os erros de script em `T1X.Coop.console.log` — foi assim que as listas de argumentos foram descobertas.

## Rede

`StatePacket` (empacotado, 96 bytes, `kind 1`): `magic 'TLCO'`, `version 5`, `kind`, `seq`, `pos[3]`, `rot[4]`, `flags` (bit0 agachado, bit1 morto), `task[48]` (só exibição, sanitizado), `health`. Validações na recepção: tamanho exato, IP de origem == parceiro configurado, magic, versão, posição finita e plausível, quaternion unitário. A sequência mais nova vale; o estado expira em 500 ms. Pacotes de tamanho diferente são os do mundo compartilhado (`kind 2` inimigos, `kind 3` relatórios), validados à parte (contagem, floats, faixa de vida).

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
| `dem <0-5|off>`, `npcs`, `world …`, `taskfind <sid> [list]` | demeanor da companheira, censo de NPCs, mundo compartilhado/regras, tarefas |

## Ferramentas (`tools/`)

- `coopctl.ps1` — manda um comando de controle. `pad.ps1` — macros de controle. `restart-game.ps1`, `play-task.ps1` — ciclo de desenvolvimento.
- `fakepeer.ps1` — reproduz uma gravação como se fosse um segundo PC, por UDP de verdade (`net start 127.0.0.1 47601 47602` no lado do jogo). `-Static x,y,z`, `-Health`, `-Task` pra montar cenas.
- `cleanshot.ps1` — captura em resolução cheia sem overlays de debug. `capture-burst.ps1` — quadros pra GIFs.
- `re/` — `disasm.py`, `strxref.py`, `dispxref.py`, `vtfind.py`, `memscan.py`, scripts headless do Ghidra e `decomp.ps1` (o stdin **precisa** vir de um arquivo, senão a JVM morre quando o decompilador inicia).

## Problemas em aberto

1. **Mirar/atirar da Ellie NPC.** O dano do companion já chega ao host pelo mundo compartilhado, mas a buddy não saca a arma fora de combate: `npc-weapon-up`, `npc-aim-at-point` e `npc-fire-once-at-position` não têm efeito visível nela.
2. **Modelo do Joel no fantoche.** Forçar o visual do Joel na buddy feminina faz o spawn dela falhar (esqueleto/arquétipo incompatível). Precisa de um arquétipo de buddy masculino spawnado na fase.
3. **Mundo compartilhado v2.** Animações de ataque dos inimigos são locais em cada PC (só posição/vida/morte sincronizam); itens, portas e scripts de encontro ainda são separados.
4. **Teste real entre dois PCs.** Tudo foi validado num PC com o parceiro falso (`fakepeer.ps1`, `fakeworld.ps1`).
