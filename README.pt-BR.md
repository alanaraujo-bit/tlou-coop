<div align="center">

# TLOU Co-op

### Co-op na campanha de *The Last of Us Part I* no PC — um de vocês é o Joel, o outro é a Ellie.

[![Status](https://img.shields.io/badge/status-experimental%20v0.3-orange?style=for-the-badge)](#roadmap)
[![Jogo](https://img.shields.io/badge/TLOU%20Part%20I-v1.1.3%20(build%203817329)-2e7d32?style=for-the-badge)](#requisitos)
[![Licença](https://img.shields.io/badge/licen%C3%A7a-MIT-blue?style=for-the-badge)](LICENSE)

**🇺🇸 [Read in English](README.md)**

<img src="docs/images/hero-host-view.jpg" alt="Joel no beco enquanto a Ellie, controlada pelo segundo jogador, anda ao lado" width="100%">

<sub>PC do Joel. A Ellie subindo o beco é o outro jogador, pela rede. No canto: o HUD de co-op.</sub>

</div>

---

## O que é

*The Last of Us Part I* não tem campanha multiplayer. O **TLOU Co-op** é um mod de código aberto que transforma a companheira num segundo jogador humano:

- Cada PC roda a própria cópia do jogo, no mesmo capítulo.
- O jogador 1 (**host**) é o Joel. O jogador 2 (**companion**) é a Ellie — o mod troca o personagem dele usando o suporte nativo do jogo a Ellie jogável.
- Em cada PC, a Ellie NPC passa a ser o outro jogador: ela anda, trota e corre até onde o seu amigo está, com a navegação e as animações do próprio jogo.
- Um HUD mostra se vocês estão conectados, a vida do parceiro, e avisa se vocês foram parar em trechos diferentes.

Ainda é cedo e tem arestas, mas já dá a *sensação* de jogar junto. A meta é um co-op o mais perto do nativo que a engenharia reversa permitir — e é um projeto da comunidade, então chega mais.

<div align="center">
<img src="docs/images/ellie-follows.gif" alt="Ellie andando até onde está o jogador remoto" width="70%">
</div>

## Recursos

- 🎮 **Dois papéis:** `host` joga de Joel; `companion` vira a Ellie jogável automaticamente.
- 🧍 **Fantoche natural:** a Ellie NPC é guiada com o `npc-move-to` do jogo (anda, vira, corre como a IA). Só teleporta se ficar a mais de 8 m.
- 📡 **Rede leve:** pacotes UDP de 96 bytes a ~60 Hz (posição, rotação, postura, trecho, vida). Pacotes de qualquer IP que não seja o do parceiro são descartados.
- 🟢 **HUD de co-op:** conectado / aguardando / trecho diferente / parceiro caiu, com a vida do parceiro.
- 🧰 **Instalador:** o `INSTALAR.ps1` pergunta "Joel ou Ellie?" e o IP do amigo, e faz o resto.
- 🧪 **Testável sem amigo:** um parceiro falso (`tools/fakepeer.ps1`) reproduz movimento gravado por UDP de verdade.

| Conectado | Aguardando | Trecho diferente | Parceiro caiu |
|---|---|---|---|
| ![](docs/images/hud-connected.png) | ![](docs/images/hud-waiting.png) | ![](docs/images/hud-different-task.png) | ![](docs/images/hud-partner-down.png) |

<table>
<tr>
<td width="50%"><img src="docs/images/host-ellie-puppet.jpg"><br><sub><b>Host (Joel).</b> A Ellie está onde o companion está.</sub></td>
<td width="50%"><img src="docs/images/companion-view.jpg"><br><sub><b>Companion (Ellie).</b> Você joga de Ellie; a NPC à frente representa o host.</sub></td>
</tr>
</table>

## Requisitos

- Uma cópia legítima de **The Last of Us Part I** para PC, versão **1.1.3 (build 3817329)** nos **dois** PCs.
- Windows 10/11 x64.
- Conexão UDP entre vocês: mesma rede, ou uma VPN de jogos (**Tailscale**, **ZeroTier**, **Radmin VPN** — o jeito mais fácil, sem abrir porta).

## Instalação

1. Baixe o **`TLOU-Coop-*.zip`** mais recente em [Releases](../../releases).
2. Feche o jogo e descompacte.
3. Botão direito em **`INSTALAR.ps1` → Executar com o PowerShell** e responda: Joel (1) ou Ellie (2), IP do amigo, porta (padrão `47601`, igual nos dois).
4. Se o Firewall perguntar, permita o jogo em redes privadas.

## Como jogar

1. Abram o jogo. Na tela de título, abram o menu de debug: **Back + L3** (ou **Ctrl + ~**).
2. **Tasks → Play Task** → os dois escolhem o **mesmo capítulo e tarefa**.
3. Esperem o HUD ficar verde. No PC do companion, deixem o jogo pausar e trocar pra Ellie sozinho (não mexam no controle por ~10 s).

## Roadmap

- [x] Injeção, menu de debug, controle virtual sem roubar foco
- [x] Achar e acompanhar jogador e companheira (realocação e troca de fase)
- [x] Rede com validação, HUD, vida
- [x] Companion reespawnado como Ellie jogável
- [x] Movimento natural da companheira via `npc-move-to`
- [x] Instalador e teste de ponta a ponta com parceiro falso
- [ ] **Agachar / mirar / atirar no fantoche** (a postura já vai pela rede; falta a NPC obedecer)
- [ ] Modelo do Joel no fantoche do PC do companion
- [ ] Mundo compartilhado: inimigos, mortes/checkpoints, itens
- [ ] Capítulos em que a companhia não é a Ellie (Tess, Bill, Henry…)

## Contribuindo

Engenharia reversa, C++, testes com um amigo — toda ajuda vale. Veja o **[CONTRIBUTING.md](CONTRIBUTING.md)** e a **[documentação técnica](docs/ARCHITECTURE.md)**.

## Créditos e aviso

Baseado no `T1X.DebugFeatures` de [illusion0001](https://github.com/illusion0001/Windows-Game-Patches) (MIT) e no [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) (MIT).

Projeto de fã, sem fins lucrativos e **sem vínculo com a Naughty Dog, Sony Interactive Entertainment ou PlayStation**. Este repositório não contém código nem assets do jogo; você precisa da sua própria cópia legítima. Mods podem corromper saves ou derrubar o jogo — faça backup e use por sua conta.
