# sfxPackager

**A lightweight, open-source, scriptable installer and self-extracting package creator for Windows.**

Copyright © 2013-2026 Keelan Stuart

**sfxPackager is an installer system for Windows, designed to be easily customizable and accessible to people with a wide range of technical know-how.**

**[Download the latest release](https://github.com/keelanstuart/sfxPackager/releases/latest)**

## License

sfxPackager is free and open-source software, distributed
under the [MIT License](LICENSE). Use it for personal or
commercial projects.

## Why sfxPackager?

Create a project, add your files, configure your package visually, and build. When you need more than the basics, sfxPackager includes an integrated JavaScript interpreter with a robust installer-centric API, letting you customize installation behavior without giving up the simplicity of the project-based workflow.

The result is a **compact, self-contained Windows installer**.

For straightforward applications, creating an installer can be almost entirely point-and-click. For complicated ones, the scripting system is there when you need it.

That combination lets sfxPackager stay simple without being simplistic.

Build your project once and rebuild it whenever your application changes. Files, installation paths, properties, scripts, license information, custom content, and other package settings remain part of the project rather than becoming another collection of build steps you have to reproduce.

<table>
  <tr>
    <td rowspan="2" width="58%" valign="middle" align="center">
      <img src="Samples/example_packager2.png" width="100%"
           alt="sfxPackager project editor">
      <br><sub><b>sfxPackager project editor</b></sub>
    </td>
    <td width="42%" valign="middle" align="center">
      <img src="Samples/example_welcome1.png" width="95%"
           alt="Custom HTML installer welcome screen">
      <br><sub><b>Custom HTML installer welcome screen</b></sub>
    </td>
  </tr>
  <tr>
    <td rowspan="2" valign="middle" align="center">
      <img src="Samples/example_options1.png" width="95%"
           alt="Script-defined installer options">
      <br><sub><b>Script-defined installer options</b></sub>
    </td>
  </tr>
  <tr>
    <td rowspan="2" valign="middle" align="center">
      <img src="Samples/example_wizard.png" width="80%"
           alt="Script function wizard">
      <br><sub><b>Script function wizard</b></sub>
    </td>
  </tr>
  <tr>
    <td valign="middle" align="center">
      <img src="Samples/example_license1.png" width="95%"
           alt="License acceptance dialog">
      <br><sub><b>License acceptance dialog</b></sub>
    </td>
  </tr>
</table>

## Features

* **Self-contained installers** - Create compact Windows executables containing everything needed to install your application. The installer itself adds less than 4 MB of overhead... and FastLZ payload compression strikes an excellent balance between compression ratio and speed.

* **Project-based workflow** - Configure an installer once, then rebuild it as your application changes.

* **Build-system friendly** - Add directories dynamically at build time and invoke sfxPackager from the command line, allowing an .sfxpp project to become the final packaging step in your application's build.

* **Integrated JavaScript scripting** - JavaScript hooks for initialization, pre-install, pre-file, post-file, and post-install let you customize installation behavior from beginning to end. Scripts can manipulate files and the Registry, launch processes, create shortcuts, download content, perform license validation, and more.

* **Encryption** - Add a password to protect and secure your archives.

* **Uninstall support** - Optionally journals installation activity and automatically removes installed files, shortcuts, and empty directories. Registers the uninstaller with Windows while preserving user-created content.

* **"TEST ONLY" mode** - Run the complete installation process without making filesystem changes, making it easy to verify destinations and script behavior before deploying.

* **Drag-and-drop packaging** - Add and organize files without maintaining complicated packaging scripts or manifests.

* **Script-defined installer options** - Define custom properties in your initialization script and sfxPackager automatically exposes them to users in the configuration dialog; retrieve their values later during installation.

* **Script function wizard** - configure parameters and insert complete function calls with the modeless wizard dialog; provides interactive API documentation, type-specific input controls, parameter descriptions, default values, and a live code preview.

* **Dynamic paths** - Use Windows environment variables and Registry values when constructing installation paths.

* **Custom HTML content** - Supply your own welcome, license, and informational content either inline or from external files.

* **Windows executable metadata** - Customize product information, company name, version, and copyright information displayed in Windows file properties.

* **Remote package content** - Use URLs as file sources to download content at installation time rather than embedding everything in the package.

* **Code-signing compatible** - Generated installers are designed to support Windows Authenticode signing without interfering with embedded package data.

* **License validation support** - Built-in facilities help applications incorporate custom licensing and validation workflows.

* **Unicode throughout** - Designed for modern Windows applications and filenames.

* **Large package support** - Handle archives larger than 4 GB using external package data; fully self-contained installers support packages up to 4 GB.

## Getting Started

The easiest way to learn sfxPackager is to see it in action.

**[Watch the sfxPackager tutorial series on YouTube](https://www.youtube.com/playlist?list=PLaed72lE3UjgzdL1qOys-vxemSUOeGJWf)**

The tutorials walk through creating real packages and demonstrate both the basic workflow and the more advanced capabilities available through scripting.

For a more complete reference:

**[Read the sfxPackager User's Guide](sfxPackager_Users_Guide.pdf)**

## Philosophy

**Start visually and only script what needs scripting. Be efficient and effective; as simple as possible and no simpler.**

That's it.
