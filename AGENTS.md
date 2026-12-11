# Project context

This workspace is for experimenting with the BeagleY-AI development board and learning how to use it.

## Setup

`./setup.py` must download all software required for this repository.
Give each setup stage its own named function in `setup.py`.

## Git commits

- Use Conventional Commits: `type(project): summary` for project-specific
  changes and `type: summary` for repository-wide or shared changes.
- Use the exact directory name under `projects/` as the scope, for example
  `feat(base-linux): build a bootable Linux hello image`.
- Choose the type by intent: `feat` for new functionality, `fix` for bug
  fixes, `docs` for documentation, and `chore` for setup or maintenance.
- Write a short, imperative summary. Keep each commit focused and include
  the code and build rules it needs to work on its own.
