<div align="center">

# TLOU Co-op

### Co-op na campanha de *The Last of Us Part I* no PC — um de vocês é o Joel, o outro é a Ellie.

[![Status](https://img.shields.io/badge/status-experimental%20v0.3-orange?style=for-the-badge)](#-3-próximos-passos)
[![Jogo](https://img.shields.io/badge/TLOU%20Part%20I-v1.1.3%20(build%203817329)-2e7d32?style=for-the-badge)](#requisitos)
[![Plataforma](https://img.shields.io/badge/plataforma-Windows%20x64-0078d4?style=for-the-badge&logo=windows)](#requisitos)
[![Licença](https://img.shields.io/badge/licen%C3%A7a-MIT-blue?style=for-the-badge)](LICENSE)

**🇺🇸 [Read in English](README.md)**

<img src="docs/images/journey/02-now-host-annotated.pt-BR.jpg" alt="Joel no beco enquanto a Ellie, controlada pelo segundo jogador pela rede, anda ao lado. Anotações indicam o HUD de co-op, a Ellie do amigo e o jogador local." width="100%">

<sub>Captura real do jogo, gráficos no Ultra. A Ellie à direita é um segundo jogador humano, em outro PC.</sub>

</div>

---

*The Last of Us Part I* nunca teve campanha co-op. Este projeto é uma tentativa aberta, feita pela comunidade, de criar uma — fazendo engenharia reversa da versão de PC e transformando a Ellie num segundo jogador humano.

<div align="center">
<img src="docs/images/journey/journey-timeline.pt-BR.png" alt="A jornada do projeto: de onde saímos, onde estamos, próximos passos e o objetivo final" width="100%">
</div>

## 🕯️ 1. De onde saímos

<img src="docs/images/journey/01-before-solo.jpg" alt="O jogo original: Joel e a Ellie controlada pela IA" width="100%">

O jogo é estritamente single-player. A Ellie é uma companheira roteirizada que só a IA do jogo controla.

No começo **não havia nada em que se apoiar**: nenhum código de multiplayer na campanha (a camada de rede da engine existe, mas nenhum gameplay é sincronizado), nenhum SDK nem ferramenta de mod, a lógica do jogo em scripts compilados dentro de arquivos comprimidos com Oodle, e personagens que a engine muda de lugar na memória o tempo todo. A primeira pergunta não era *como* fazer co-op — era se dava pra fazer.

## 🎮 2. Onde estamos — v0.3

**Seu amigo joga de Ellie, no PC dele, dentro do seu jogo.**

<table>
<tr>
<td width="50%"><img src="docs/images/journey/02-now-host.jpg" alt="Visão do host"><br><sub><b>Host (Joel).</b> A Ellie está onde o seu amigo está de verdade.</sub></td>
<td width="50%"><img src="docs/images/journey/03-now-companion.jpg" alt="Visão do companion"><br><sub><b>Companion (Ellie).</b> Seu amigo joga de Ellie; a personagem à frente dele representa você.</sub></td>
</tr>
</table>

<div align="center">
<img src="docs/images/journey/ellie-follows.gif" alt="Ellie descendo o beco até onde está o jogador remoto" width="80%">
<br><sub>A Ellie indo até a posição do jogador remoto com a navegação e as animações dela — não é um fantasma teleportando. (<a href="docs/images/journey/ellie-follows.mp4">MP4</a>)</sub>
</div>

O que já funciona:

| | |
|---|---|
| 🎭 **Dois papéis** | `host` joga de Joel. `companion` vira automaticamente a Ellie jogável do próprio jogo (o jogo pausa ~10 s durante a troca). |
| 🧍 **Fantoche natural** | A Ellie é guiada com o `npc-move-to` do jogo: desvia, vira e muda de passo como a IA, acompanhando a velocidade do seu amigo. Só teleporta se ficar a mais de 8 m. |
| 📡 **Rede leve** | Pacotes UDP de 96 bytes a ~60 Hz: posição, rotação, postura, trecho atual e vida. Pacotes de qualquer um que não seja o parceiro são descartados. |
| 🟢 **HUD de co-op** | Conexão, vida do parceiro e avisos de trecho diferente ou parceiro caído. |
| 🧰 **Instalador** | O `INSTALAR.ps1` pergunta "Joel ou Ellie?" e o IP do amigo, e instala tudo. |
| 🧪 **Testável sozinho** | Um parceiro falso reproduz movimento gravado por UDP de verdade, pra testar a rede inteira num PC só. |

**O HUD**

| | |
|---|---|
| Conectado | ![conectado](docs/images/hud-connected.png) |
| Parceiro ferido | ![vida baixa](docs/images/hud-low-health.png) |
| Aguardando parceiro | ![aguardando](docs/images/hud-waiting.png) |
| Trecho diferente | ![trecho diferente](docs/images/hud-different-task.png) |
| Parceiro caiu | ![caiu](docs/images/hud-partner-down.png) |

<details>
<summary><b>Como chegamos aqui (marcos)</b></summary>

1. Abrimos os arquivos do jogo (PSARC + Oodle) e achamos 4.800 scripts de gameplay compilados.
2. Achamos uma camada de rede dormente no executável — mas nenhum gameplay sincronizado. O co-op teria que ser escrito do zero.
3. Usamos a restauração do menu de debug feita pela comunidade pra ter menu de dev e seleção de capítulo.
4. Controlamos o jogo com um controle virtual sem roubar o foco da janela, pra testar tudo de forma automática.
5. Localizamos o jogador e depois a Ellie — e resolvemos a engine mudando personagens de lugar na memória acompanhando os registros de processo dela.
6. Rede UDP; a Ellie passou a copiar um jogador remoto.
7. Desligamos a IA da Ellie pro fantoche e depois achamos um jeito melhor: a nativa de script `npc-move-to`, que dá movimento natural com a IA ligada.
8. Fizemos o segundo jogador *virar* a Ellie usando o caminho do próprio jogo pra Ellie jogável — estável só com o jogo pausado.
9. HUD, vida, instalador, testes de ponta a ponta com parceiro falso, capturas em qualidade Ultra.

A história técnica completa está em **[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)**.
</details>

## 🧭 3. Próximos passos

| Área | Status | O que falta |
|---|---|---|
| Movimento e navegação | ✅ Pronto | — |
| Rede, HUD, vida | ✅ Pronto | Sessões de teste reais entre dois PCs |
| **Agachar / mirar / atirar** | 🟡 Pesquisando | A postura já vai pela rede; a NPC ainda não obedece. Pistas no documento de arquitetura. |
| Modelo do Joel no PC do companion | 🔴 Bloqueado | A companheira feminina não aceita o modelo do Joel; precisa de um arquétipo masculino na fase. |
| Inimigos, mortes e checkpoints compartilhados | ⚪ Planejado | Um mundo único em vez de dois paralelos. |
| Capítulos com Tess, Bill, Henry… | ⚪ Planejado | Generalizar o rastreio da companhia além da Ellie. |
| Seguir o trecho do host sozinho | ⚪ Planejado | Hoje o HUD avisa; o pulo é manual. |

Quer pegar um desses? Veja o **[CONTRIBUTING.md](CONTRIBUTING.md)**.

## 🌉 4. O objetivo

<img src="docs/images/journey/04-goal-pittsburgh.jpg" alt="Joel olhando Pittsburgh e a ponte: 'Lá está a ponte; é a nossa saída.'" width="100%">

> *"Lá está a ponte; é a nossa saída."*

A campanha inteira, do começo ao fim, com um amigo. Toda companhia jogável, um mundo só — inimigos, itens, mortes — e um co-op que pareça ter vindo com o jogo. De Boston a Salt Lake City, juntos.

---

## Requisitos

- Uma cópia legítima de **The Last of Us Part I** para PC, versão **1.1.3 (build 3817329)** nos **dois** PCs.
- Windows 10/11 x64.
- Conexão UDP entre vocês: mesma rede, ou uma VPN de jogos (**Tailscale**, **ZeroTier**, **Radmin VPN** — o jeito mais fácil, sem abrir porta).

## Instalação

1. Baixe o **`TLOU-Coop-*.zip`** mais recente em [Releases](../../releases).
2. Feche o jogo e descompacte.
3. Botão direito em **`INSTALAR.ps1` → Executar com o PowerShell** e responda: Joel (1) ou Ellie (2), IP do amigo e porta UDP (padrão `47601`, igual nos dois).
4. Se o Firewall perguntar, permita o jogo em redes privadas.

## Como jogar

1. Abram o jogo. Na tela de título, abram o menu de debug: **Back + L3** (ou **Ctrl + ~**).
2. **Tasks → Play Task** → os dois escolhem o **mesmo capítulo e tarefa**.
3. Esperem o HUD ficar verde. No PC do companion, deixem o jogo pausar e trocar pra Ellie sozinho (não mexam no controle por ~10 s).

## Contribuindo

Engenharia reversa, C++, testes com um amigo — toda ajuda vale. Veja o **[CONTRIBUTING.md](CONTRIBUTING.md)** e a **[documentação técnica](docs/ARCHITECTURE.md)**.

## Créditos e aviso

Baseado no `T1X.DebugFeatures` de [illusion0001](https://github.com/illusion0001/Windows-Game-Patches) (MIT) e no [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) (MIT).

Projeto de fã, sem fins lucrativos e **sem vínculo com a Naughty Dog, Sony Interactive Entertainment ou PlayStation**. As capturas mostram o jogo rodando com este mod e servem pra documentar o projeto. Este repositório não contém código nem assets do jogo; você precisa da sua própria cópia legítima. Mods podem corromper saves ou derrubar o jogo — faça backup e use por sua conta.
