# CLAUDE.md

Alle projectregels staan in AGENTS.md. Lees en volg die volledig.

@AGENTS.md

## Specifiek voor Claude Code
- Sub-agents: gebruik de Agent-tool, laat ze in de achtergrond draaien en blijf zelf beschikbaar voor de gebruiker.
- Modelkeuze per sub-agent: `haiku` voor zoeken en lezen, `sonnet` voor implementatie en tests, `opus` voor architectuur, reverse engineering en lastige bugs.
- Uurlijkse controle van `patatties/gamesdev-tracker` en de issues van `patatties/slender-online`: geregelde taak, niet een sessiegebonden cron.
