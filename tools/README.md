# tools/

🇺🇸 [English version](README.en.md)

Scripts PowerShell que conversam com o mod rodando, pelo servidor de controle dele (`UDP 127.0.0.1:47600`). Eles assumem que este repositório está dentro da pasta do jogo, ou que `$env:TLOU_DIR` aponta pra pasta do jogo.

| Script | Pra quê |
|---|---|
| `coopctl.ps1 "<cmd>"` | Manda um comando de controle e mostra a resposta (veja docs/ARCHITECTURE.md). |
| `pad.ps1 a:100 stick:0,32000,0,0:2000 …` | Macros do controle virtual (botões, analógicos, tempo segurando). |
| `restart-game.ps1` | Copia o ASI recém-compilado pro jogo e reinicia. |
| `play-task.ps1 -Chapter N -Task M` | Vai pra um capítulo/tarefa pelo menu de debug, a partir da tela de título. |
| `fakepeer.ps1 -Track coop-x.track -Loop` | Faz o papel do segundo PC por UDP de verdade (`-Static`, `-Health`, `-Task`, `-Crouch`). |
| `fakeworld.ps1 -Play companion|host` | Faz o outro PC no mundo compartilhado: lista os inimigos do host, manda dano/abate (`-Name`, `-Health`, `-Kill`) ou finge ser o host (`-Pos`). |
| `dev-cycle.ps1 [-Chapter -Task]` | Copia o ASI, reinicia, carrega o capítulo e acha a companheira — um comando. |
| `shot.ps1 [-X -Y -W -H]` | Print pequeno de uma região (sem overlays) pra checagens automáticas. |
| `dismiss-dialogs.ps1` | Clica "Não" no aviso de modo seguro e "Não enviar" no relatório de crash (testes sem ninguém no PC). |
| `package.ps1` | Gera `dist/TLOU-Coop-*.zip` (precisa de `$env:UAL_DLL`). |
| `cleanshot.ps1 -Out x.jpg` | Print em resolução cheia sem os overlays de debug. |
| `console.ps1` | Lê o console de debug da engine (`bShowDebugConsole = true`). |
| `capture-burst.ps1` | Quadros de tela pra GIFs. |
| `ahead.ps1`, `movetest.ps1`, `crouchquiz*.ps1` | Experimentos de movimento / postura da companheira. |
| `statediff.ps1`, `objdiff.ps1`, `followers.ps1`, `vtsimilar.ps1`, `handleslot.ps1` | Pesquisa de memória (achar campos, classes, handles). |
| `focus.ps1`, `key.ps1`, `keypost.ps1` | Experimentos de entrada (o jogo ignora teclado injetado; use o `pad.ps1`). |
| `re/` | Análise estática: desmontador (capstone), xrefs de strings/deslocamentos, localizador de vtables, scanner de memória, scripts headless do Ghidra. |
