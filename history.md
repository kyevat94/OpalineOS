# Histórico do OpalineOS

Registro de tudo o que foi feito no OpalineOS, etapa por etapa, com datas e commits. O plano e as
decisões de projeto ficam no [`project.md`](project.md); este arquivo conta **o que aconteceu e
quando**. É atualizado a cada conversa: toda alteração entra aqui, a mais nova no topo de cada lista.

- Datas no formato AAAA-MM-DD (horário de Brasília).
- "Push" indica quando o trabalho foi enviado ao GitHub
  ([kyevat94/OpalineOS](https://github.com/kyevat94/OpalineOS), branch `main`).
- Os commits de E0 e E1 aparecem no git com data de 2026-11-19 porque foram reescritos (troca do
  e-mail do autor pelo endereço privado do GitHub); as datas reais estão abaixo.

---

## Linha do tempo

| Data | Etapa | Entrega | Commit | Push |
|---|---|---|---|---|
| 2026-11-28 | E7.5 | Lista de testes do CPython, `pipe2(O_NONBLOCK)`, `lseek` em `/dev/null`, 256 descritores | `024de28` | não |
| 2026-11-28 | E7.5 | Scripts `#!`, `/bin/sh` e `/usr/bin/env`, shell roda scripts e aceita `;` `&&` `\|\|` | `75d0952` | não |
| 2026-11-27 | E7.5 | `getcwd` longo, `getrusage`, prioridades, tamanho de pipe, relógios de CPU | `ff5dcb0` | não |
| 2026-11-27 | E7.5 | Achados da suíte do CPython: `renameat`, `sched_getaffinity`, `rt_sigtimedwait` | `7d5be16` | não |
| 2026-11-27 | E7.5 | `/dev/shm`, `multiprocessing` | `c32a0e3` | não |
| 2026-11-27 | E7.5 | `sendmsg`/`recvmsg`, `SCM_RIGHTS`, `SCM_CREDENTIALS`, opções de socket | `ec01176` | não |
| 2026-11-27 | E7.5 | Sockets AF_UNIX: fila de mensagens, datagramas, seqpacket | `17a2d66` | não |
| 2026-11-27 | E7.5 | Sockets AF_UNIX de fluxo | `935b6b0` | não |
| 2026-11-27 | E7.5 | Pipes com nome, inodes de socket, `mknod`, `fallocate` | `229b2a7` | não |
| 2026-11-27 | E7.5 | `execveat`, `times`, `waitid`, `sched_*`, `fadvise64`, `fchmodat2` | `c0aeccc` | não |
| 2026-11-27 | E7.5 | `truncate`, testes do CPython no disco, build incremental do kernel | `5631582`, `c4eaef2`, `35d4061` | não |
| 2026-11-27 | E7.4 | Python dinâmico, `ctypes`, headers, extensão C de terceiros, `statfs` | `9da868d`, `6af93f0`, `3af8708` | não |
| 2026-11-27 | E7.3 | zlib 1.4, SQLite 3.54.1, libffi 3.8.2, novas system calls | `ad3f948`, `34b7018`, `7f245fb` | não |
| 2026-11-27 | E7.2 | REPL do Python no console | `77f54fa` | não |
| 2026-11-27 | E7.1 | CPython 3.14.7 estático, stdlib no disco | `3a092a0`, `a948455` | não |
| 2026-11-27 | SE4 ✅ | Revisão independente com subagentes, cerca de 40 correções | `4cbb140` | 2026-11-27 |
| 2026-11-26 | Design | Tema escuro no mockup | `385943c` | 2026-11-27 |
| 2026-11-21 | SE3 ✅ | termios, `select`, `O_NONBLOCK`, shell novo sobre a musl | `1365e04` | 2026-11-21 |
| 2026-11-21 | SE2 ✅ | Journal no EFS3, links simbólicos e físicos | `3a62015` | 2026-11-21 |
| 2026-11-21 | Design | Relevo suave (neumorfismo), `opaline-relief`, mockup da área de trabalho | `40b3d67`, `5d9b829` | 2026-11-21 |
| 2026-11-21 | SE1 ✅ | Copy-on-write, memória compartilhada, relógio real, permissões, controle de tarefas | `ddb012d` | 2026-11-21 |
| 2026-11-20 | E6 ✅ | Camada POSIX, musl, carregador dinâmico | `8510111` | 2026-11-20 |
| 2026-11-19 | E5 ✅ | AHCI, EFS3, VFS, pipes, terminal, shell; edição de linha e desligamento ACPI | `3aa7629`, `9fc7691`, `0bf5b2f` | 2026-11-19 |
| 2026-11-19 | E4 ✅ | Processos em modo usuário, ELF, system calls | `319633b` | 2026-11-19 |
| 2026-11-19 | E3 ✅ | Timer do APIC, threads, escalonador preemptivo | `880c1fc` | 2026-11-19 |
| 2026-11-19 | E2 ✅ | Memória física, paginação, heap | `a2b2b7f` | 2026-11-19 |
| 2026-11-17 | E1 ✅ | Kernel de 64 bits, console UTF-8, exceções | `d363197` | 2026-11-19 |
| 2026-11-17 | E0 ✅ | Toolchain, bootloader UEFI, imagem de disco | `4066036` | 2026-11-19 |
| 2026-11-17 | Concepção | Nome, arquitetura, licença, plano de etapas | — | — |

---

## Concepção — 2026-11-17

- O projeto nasceu como **ErickOS 3**, sucessor do ErickOS v2 (sistema de 32 bits em BIOS, sem
  paginação). Decidiu-se escrever um **kernel novo** em vez de evoluir o v2: x86-64, UEFI, modo
  usuário (ring 3), executáveis ELF64.
- O plano inicial de uma linguagem própria (PyOS 3, compilada antes da execução) foi trocado pelo
  **CPython oficial** sobre a **musl** e uma camada **POSIX**, para usar o ecossistema real (pip,
  PyPI). Velocidade extra com mypyc/Cython.
- Kernel **monolítico modular**; ABI de system calls **mista**: a numeração do Linux x86-64 para
  POSIX, mais chamadas próprias a partir de 1000.
- Nome escolhido: **OpalineOS** (pesquisa de nomes no apêndice A do `project.md`). Toolkit de
  interface inicialmente chamado `opaline-vitrum`, com visual de vidro escuro e coral.
- Licença **GPL-3.0-or-later** para o sistema e **LGPL-3.0-or-later** para as bibliotecas usadas
  por apps; cabeçalho SPDX em todo arquivo-fonte, copyright "The OpalineOS authors".
- Tudo em **inglês** (interface, APIs, código, documentação técnica), com interface em en-US e
  pt-BR trocável sem reiniciar; o `project.md` fica em português.
- Meta de longo prazo: rodar em PC real, com **dual boot** com o Windows. Fonte Inter.
- Roteiro de etapas E0 a E15 escrito no `project.md` (seção 8).

## E0 — toolchain e imagem de disco (concluída 2026-11-17)

- Build com clang/lld/NASM controlado por `tools/build.py`; bootloader UEFI mínimo; imagem
  GPT/FAT32 gerada por um script próprio em Python (`tools/mkimage.py`).
- Testes automáticos sem janela no QEMU (com OVMF) e no VirtualBox (`tools/vm.py`), lendo a porta
  serial. QEMU 11.1 instalado. Repositório git iniciado.

## E1 — kernel de 64 bits (concluída 2026-11-17)

- Kernel no *higher half*, console UTF-8 no framebuffer com fonte própria (derivada da DejaVu Sans
  Mono), GDT/TSS/IDT, tela de pânico com diagnóstico de exceções.
- Lição do VirtualBox: o firmware dele quebra em `ExitBootServices` com tipos de memória reservados
  ao sistema; o bootloader usa só `EfiLoaderData`.

## E2 — memória (concluída 2026-11-19)

- Bitmap de páginas físicas, tabelas de páginas próprias (W^X, NX, sem mapeamento de identidade,
  framebuffer write-combining), heap com slabs e detecção de liberação dupla, autoteste a cada boot.

## E3 — escalonador (concluída 2026-11-19)

- Timer do LAPIC a 1000 Hz calibrado contra o PIT, threads do kernel com escalonador round-robin
  preemptivo (fatias de 10 ms), pilhas com página de guarda, spinlocks.

## E4 — modo usuário (concluída 2026-11-19)

- Processos com espaço de endereços próprio, carregador ELF64, SYSCALL/SYSRET com a numeração do
  Linux e verificação de ponteiros, FPU por thread; um programa com erro encerra só o processo.

## E5 — arquivos e terminal (concluída 2026-11-19)

- PCI + AHCI, cache de blocos, partição raiz **EFS3** (sistema de arquivos próprio, nomes UTF-8 em
  NFC), VFS, devfs, pipes, terminal com teclado PS/2, `spawn` + `wait4`, shell mínimo.
- `tools/efs3.py` cria imagens EFS3 no Windows e faz fsck. Testes novos: shell digitado pelo QEMU
  e persistência em dois boots com fsck.
- Depois: edição de linha no terminal (setas, Home/End, histórico), cursor piscando, desligamento
  e reinício por ACPI; sair do shell principal desliga a máquina.
- O repositório foi publicado no GitHub (público) em 2026-11-19, com o e-mail privado do GitHub.

## E6 — POSIX e musl (concluída 2026-11-20)

- musl 1.2.6 sem modificações, compilada por script próprio (`tools/ports/musl.py`, SHA-256
  conferido, patch de CVE), `libc.so` como carregador dinâmico `/lib/ld-musl-x86_64.so.1`.
- Kernel: memória por processo com paginação sob demanda, `mmap`/`munmap`/`mprotect`/`brk`,
  sinais, `fork`/`execve`, threads e futex. `posixtest` (programa C sobre a musl) roda a cada boot,
  nas versões dinâmica e estática.

## SE1 — o que a E6 simplificou (concluída 2026-11-21)

- Sub-etapas SE1–SE4 criadas a pedido do dono do projeto, para resolver tudo o que ficou
  simplificado antes da E7.
- Contagem de referências de páginas, copy-on-write, `MAP_SHARED` real com cache de páginas
  coerente com `read`/`write`, futex compartilhado, `mremap`, `execve` com várias threads, relógio
  real (RTC), tempos de arquivo, usuários e permissões POSIX (o sistema ainda inicia como root;
  login fica para a E15), programas setuid, grupos de processos e controle de tarefas
  (Ctrl+C, Ctrl+Z, `fg`), `poll`/`ppoll`.

## Design — relevo suave (2026-11-21)

- O visual trocou **vidro** por **relevo suave (neumorfismo)**: superfícies opacas, luz e sombra
  em cache, bege porcelana com destaque verde-petróleo. Motivo: sem GPU, o desfoque do vidro é caro.
- Toolkit renomeado para **`opaline-relief`** (`from opaline import relief as rl`); o nome do
  sistema continua OpalineOS.
- Layout da área de trabalho: sem docks nem barras laterais ou inferiores; uma barra fina no topo é
  a barra de tarefas. Mockup interativo em HTML (`docs/mockup/opaline-desktop.html`) aprovado pelo
  dono do projeto; elementos afundados na cor de destaque usam sombra interna escura.

## SE2 — journal e links (concluída 2026-11-21)

- EFS3 versão 2 com **journal** de metadados em modo ordenado (uma transação por operação, commit
  com checksum, reaplicado na montagem, órfãos liberados), links **simbólicos** e **físicos**.
- Teste de queda de energia: o disco "perde energia" em 10 pontos de uma carga de cerca de 1.200
  escritas, e o fsck sai limpo em todos.

## SE3 — terminal e shell (concluída 2026-11-21)

- termios (modo canônico e cru, `VMIN`/`VTIME`), `select`/`pselect6`, `O_NONBLOCK` real.
- **Shell novo** em C sobre a musl (`programs/sh`), com `fork`/`execve`, variáveis de ambiente,
  `$VAR`/`$?`, `export`/`unset`/`env`, `ln`; o terminal é restaurado depois de cada programa.

## Design — tema escuro (2026-11-26)

- Versão escura do mockup a partir de uma referência do dono do projeto (grafite com o mesmo
  relevo, destaque teal mais claro) e botão **Dark Mode / Light Mode** nos atalhos rápidos.
- Corrigido o painel Processes do System Monitor, que não aparecia.

## SE4 — revisão independente (concluída 2026-11-27)

- **Revisão** com o Claude Code Review e quatro subagentes revisores, um por área (memória e
  processos; system calls e sinais; sistemas de arquivos; terminal, shell e testes), sobre cerca de
  8.000 linhas mudadas desde a E5. Cerca de 30 achados; 6 de segurança (um arquivo só de leitura
  podia ser reescrito; troca de binário no `execve` setuid; quatro jeitos de um programa comum
  derrubar o kernel). O journal do EFS3 passou sem achados.
- **Correções** feitas por builders em paralelo, cada um numa cópia própria do repositório (git
  worktree) e numa porta própria do QEMU; toda correção com teste que falha sem ela.
- **Segunda revisão**, só das correções: mais 8 achados, também corrigidos.
- **Decisões do dono do projeto**: barra final em nomes igual ao Linux; Esc sozinho ignorado no modo
  canônico; `TIOCSCTTY` com EPERM e sessão do terminal limpa quando o líder sai.
- **Segunda onda**: desempenho (`read()` com mapeamento compartilhado e páginas nunca tocadas),
  eco do terminal, futex, apagar arquivos enormes em várias transações, timers de intervalo
  (`setitimer`, `alarm`).
- `posixtest` foi de 149 para 257 verificações; suíte completa (15 testes, QEMU e VirtualBox) verde.
  Relatório da SE4 num documento à parte (Claude Docs). Kernel 0.6.4-se4.

## E7 — CPython (em andamento desde 2026-11-27)

Decisões do dono do projeto: **CPython 3.14.7** (igual ao Python do Windows usado no build),
**script de build próprio** (`tools/ports/cpython.py`, sem autoconf/make/WSL) e biblioteca padrão
como arquivos `.py` + `.pyc` em `/system/lib/python3.14`. Relatório da E7 num documento à parte
(Claude Docs).

- **E7.1** (2026-11-27): CPython estático com 71 módulos, stdlib no disco (que passou de 128 para
  512 MiB), `sysconfig`, `decimal`, `xml`; o kernel ganhou `socketpair`, `sendto`/`recvfrom` e
  `FIONBIO` para o asyncio. Teste `python` com smoke script.
- **E7.2** (2026-11-27): REPL `_pyrepl` no console, com cores e realce de sintaxe; o console passou
  a entender os códigos ANSI do terminal Linux; `TERM=linux`.
- **E7.3** (2026-11-27): zlib 1.4 (assinatura GPG conferida), SQLite 3.54.1, libffi 3.8.2 e
  `_ctypes`; system calls `prctl`, `getsockname`, `sendfile`, `copy_file_range`, `preadv2`/
  `pwritev2`, `membarrier`.
- **E7.4** (2026-11-27): Python dinâmico (`libpython3.14.so` + 50 módulos `.so`), `python3-static`
  como reserva, pacote `ctypes` completo, headers em `/system/include/python3.14`, extensão C de
  terceiros como `.so`, `statfs`.
- **E7.5** (2026-11-27 em diante): subconjunto da suíte oficial do CPython.
  - Build incremental do kernel; testes do CPython instalados no disco.
  - O kernel ganhou o que a suíte mostrou faltar: `truncate`, `execveat`, `times`, `waitid`,
    chamadas de escalonador, pipes com nome, inodes de socket, `mknod`, `fallocate`, **sockets
    AF_UNIX completos** (fluxo, datagrama, seqpacket, passagem de descritores e credenciais,
    opções), `/dev/shm` (para o `multiprocessing`), `rt_sigtimedwait`, `getrusage`, prioridades,
    relógios de CPU precisos, scripts `#!`, `/bin/sh` e `/usr/bin/env`, 256 descritores por processo.
  - Decisão do dono do projeto (2026-11-28): **nomes de arquivo só em UTF-8 válido** (o kernel
    rejeita os inválidos com EINVAL, diferente do Linux); os testes do CPython que dependem disso
    ficam ignorados com esse motivo.
  - `posixtest` em 529 verificações. Lista de módulos e exceções em `tests/python/cpython_tests.txt`.
  - Em andamento: teste `cpython` rodando em três máquinas virtuais em paralelo; correção de um
    travamento intermitente no `test_subprocess` e de um ciclo de diretórios no `test_tarfile`.
