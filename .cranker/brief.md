# chevoz: how the code is written

From the STYLE section of the project's CLAUDE.md; when STYLE changes, this changes with it.

- The repository is in English: identifiers, comments and documentation.
- Indent with tabs.
- A file starts with a header with its name, description, version, dates and author (Sebastian Toyos), in the
  form the repository's files use:
  /**
   *    Name:         vdp2.cpp
   *    Description:  What the file is.
   *    Version:      0.1.0
   *    Created:      DD-MM-YYYY
   *    Modified:     DD-MM-YYYY
   *    Author:       Sebastian Toyos
   */
- Markers: `//ok, DD-MM-YYYY`, `//!wip, DD-MM-YYYY`, and `//?` for open questions.
- Comments say why, with the hardware fact or the measurement that backs it.
