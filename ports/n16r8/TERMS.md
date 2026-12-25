# ET-2400 dashboard terminology

This review uses ASD-STE100 Issue 9 (2025-01-15), sections 1 through 9.
The reference is https://www.asd-ste100.org/assets/files/ASD-STE100_ISSUE9.pdf.
This review is not a certificate of conformity.

## Interface names

- **Printer** shows the print queue, network settings, and diagnostic log.
- **Scanner** controls the USB scanner.
- **Files** shows files in browser storage for this dashboard address.
- **Page editor** holds the current page sequence. The internal route remains #/process.
- **Print server** means the ESP32-S3. **Printer** means the Epson ET-2400.
- **Sent** indicates that the server sent the data. It does not confirm paper output.
- **Download** makes a separate copy of a file.
- **Remove all pages** changes the editor. **Delete** removes a file from browser storage.

## Technical vocabulary

The technical nouns include the interface names, device names, file formats, protocols, hardware labels, units, and error codes.
Technical verbs for computer operations include copy, crop, delete, deselect, download, drag, enter, export, load, print, reboot, reload, save, scan, store, update, and upload.
Use the same term for each operation. Give a corrective action after an error when the cause is known.

## Scope

The review covers dashboard text, prompts, actions, status messages, diagnostic explanations, the serial instructions, and the Windows update procedure.
Keep protocol identifiers, addresses, commands, data keys, and product names unchanged.
File names, job names, device responses, and messages from browsers, operating systems, libraries, and tools can contain other text.
