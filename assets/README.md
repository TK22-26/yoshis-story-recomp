# Windows settings artwork

`tools/embed_ui_images.py` embeds four images in the Windows executable.

- `icon.png` is the project's original egg icon from `tools/gen_icon.py`.
- TK22-26 supplied `controller-xbox.svg` and `controller-playstation.svg`.
  The PlayStation diagram omits interactive elements from the original HTML.
  Both diagrams use the settings theme's colours.
- `github-mark-white.svg` is the unmodified white Invertocat from
  [GitHub's logo download](https://brand.github.com/GitHub_Logos.zip).
  It appears beside links to the projects on GitHub.
  See the [GitHub logo policy](https://docs.github.com/en/site-policy/other-site-policies/github-logo-policy).

The UI rasterises SVGs with NanoSVG and loads fonts from Windows.
