<!-- markdownlint-disable MD041 -->
## What and why

<!-- What changes, and why. Link the issue if there is one. -->

## Tests run

<!-- Which of test/run.sh, test/run.sh fuzz, test/update.sh, test/vault.sh, test/mldsa.sh, test/ssh.sh, the site check. Or: not needed, because ... -->

## Checklist

- [ ] Every commit is signed off (`git commit -s`): I agree to the Developer Certificate of Origin (see CONTRIBUTING.md, "Commits and sign-off").
- [ ] The pre-commit hooks pass (`uvx pre-commit run --all-files`).
- [ ] No keys, passwords, addresses or network names in the change, nor in the commit messages.
- [ ] A line in `CHANGELOG.md` under "Unreleased", if users will notice the change.
- [ ] `docs/threat-model.md` updated, if the change touches a trust boundary (see CONTRIBUTING.md, "Pull requests").
- [ ] Tried on a Tab5: yes / no <!-- say which -->
