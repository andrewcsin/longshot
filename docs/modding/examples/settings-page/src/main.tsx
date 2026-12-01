// A settings page built as the Insert menu builds its own (docs/modding/ui.md, "A settings page"): the kit's Page and
// PageBody, Tabs sized by their titles, Sections, Fields (every control one width), a Choice that opens as a dropdown
// under the pointer, a Toggle, a Slider, and a Link to a page of its own with Back. The focus highlight, hover,
// scrolling the focus into view and the wheel's glide are the engine's; the frame around a hosted page (its column,
// help box and controller bar) is the host's. Nothing here is private to the menu.

import { Box, Choice, Slider, Tabs, mount, styles, useState } from "longshot/ui";
import { Checkbox, Field, Link, Page, PageBody, Section } from "longshot/ui/kit";

const s = styles({ fill: { flexGrow: 1, flexDirection: "column", size: { width: "100%" }, minSize: { height: 0 } } });

const COLOURS = ["Forest", "Fire", "Water", "Shadow", "Spirit", "Light"];

function Look({ onOpen }: { onOpen: () => void }) {
  const [colour, setColour] = useState(0);
  const [glow, setGlow] = useState(true);
  const [size, setSize] = useState(3);
  return (
    <PageBody>
      <Section title="Tunic">
        <Field label="Colour">
          <Choice label="Colour" focusKey="colour" help="The tunic's colour." options={COLOURS} value={colour}
            onChange={setColour} />
        </Field>
        <Checkbox label="Glow" focusKey="glow" help="A soft glow around Link." value={glow} onChange={setGlow} />
        <Checkbox label="Glow while the controller is in another player's hands" focusKey="glow_shared" value={glow}
          onChange={setGlow} />
        <Field label="Glow size">
          <Slider label="Glow size" focusKey="size" min={1} max={8} step={1} value={size} disabled={!glow}
            onChange={setSize} />
        </Field>
      </Section>
      <Section title="More">
        <Link label="Advanced" focusKey="advanced" help="Settings few players change." onPress={onOpen} />
      </Section>
    </PageBody>
  );
}

function Advanced({ onBack }: { onBack: () => void }) {
  const [fast, setFast] = useState(false);
  return (
    <PageBody>
      <Link back label="Back" focusKey="@back" autoFocus onPress={onBack} />
      <Section title="Advanced">
        <Checkbox label="Fast fade" focusKey="fast" value={fast} onChange={setFast} />
      </Section>
    </PageBody>
  );
}

function Settings() {
  const [tab, setTab] = useState(0);
  const [open, setOpen] = useState(false);
  if (open)
    return <Page><Advanced onBack={() => setOpen(false)} /></Page>;
  return (
    <Page hints={[{ action: "confirm", label: "Change" }, { action: "key", keyName: "R", label: "Reset all" }]}>
      <Tabs titles={["Look", "About"]} selected={tab} style={s.fill} onChange={setTab}>
        {/* (a panel a tab, only the shown one drawn) */}
        <Box style={s.fill}>{tab === 0 ? <Look onOpen={() => setOpen(true)} /> : null}</Box>
        <Box style={s.fill}>{tab === 1 ? <PageBody><Section title="About" /></PageBody> : null}</Box>
      </Tabs>
    </Page>
  );
}

mount(<Settings />, { surface: "settings" });
