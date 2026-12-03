// The UI gallery (docs/modding/ui.md, The kit): every control and container of longshot/ui/kit in one window, each
// with what it does, to try with the mouse, the keys and the controller in each Menu theme. Everything here is
// imported from the kit; longshot/ui gives the window, the text and the hooks.

import { Text, Window, mount, useState } from "longshot/ui";
import {
  Badge, Button, Card, Checkbox, Choice, Column, Divider, Fact, Field, Grid, HelpLine, Keybind, Link, Note, Page,
  PageBody, Pages, Progress, Row, Section, SettingRow, Slider, Spacer, Stack, SubPage, Tabs, TextInput,
} from "longshot/ui/kit";

const QUALITY = ["Low", "Medium", "High", "Ultra"];

function Controls() {
  const [on, setOn] = useState(true);
  const [quality, setQuality] = useState(1);
  const [volume, setVolume] = useState(70);
  const [key, setKey] = useState("F");
  const [pad, setPad] = useState("");
  const [name, setName] = useState("");
  const [presses, setPresses] = useState(0);
  return (
    <>
      <Section title="Buttons" id="buttons">
        <Row>
          <Button focusKey="default" onPress={() => setPresses(presses + 1)}>Pressed {presses}</Button>
          <Button variant="primary" onPress={() => setPresses(0)}>Primary: reset</Button>
          <Button disabled>Disabled</Button>
        </Row>
        <Field label="Secondary"><Button variant="secondary" help="A row's action.">Open the folder</Button></Field>
      </Section>
      <Section title="Inputs" id="inputs">
        <Checkbox label="Checkbox" focusKey="check" help="On or off; a click anywhere on its row." value={on}
          onChange={setOn} />
        <Field label="Choice">
          <Choice label="Choice" focusKey="choice" help="Left and Right step; A or a click opens its list."
            options={QUALITY} value={quality} onChange={setQuality} />
        </Field>
        <Field label="Slider">
          <Slider label="Slider" focusKey="slider" min={0} max={100} step={5} unit="%" value={volume}
            onChange={setVolume} />
        </Field>
        <Field label="Keybind">
          <Row>
            <Keybind label="Key" focusKey="key" value={key} onChange={setKey} />
            <Keybind label="Button" focusKey="pad" pad value={pad} onChange={setPad} />
          </Row>
        </Field>
        <Field label="TextInput">
          <TextInput label="Name" focusKey="name" value={name} placeholder="Type a name" maxLength={32}
            onChange={setName} />
        </Field>
        <Field label="Compact" compact>
          <Checkbox label="Compact" labelled={false} value={!on} onChange={(v) => setOn(!v)} />
        </Field>
        <SettingRow id="loud" />
      </Section>
    </>
  );
}

function Shows() {
  return (
    <>
      <Section title="Text" id="text">
        <Note>A Note: a line among the rows.</Note>
        <Note tone="muted" small>Muted and small.</Note>
        <Note tone="danger">Danger.</Note>
        <Fact label="Fact" value="A label and its value" />
      </Section>
      <Section title="Badges and progress" id="badges" value="4 tones">
        <Row><Badge>Plain</Badge><Badge tone="accent">Accent</Badge><Badge tone="danger">Danger</Badge></Row>
        <Column>
          <Progress value={0.7} />
          <Progress value={0.5} tone="good" />
          <Progress value={0.3} tone="warn" />
          <Progress value={0.9} tone="danger" />
        </Column>
      </Section>
      <Section title="Layout" id="layout" shut>
        <Grid columns={3}>
          <Card><Text>Card</Text></Card>
          <Card over><Text>Card over the game</Text></Card>
          <Card over compact><Text>Compact</Text></Card>
        </Grid>
        <Divider />
        <Row><Text>Row</Text><Spacer /><Text>Spacer between</Text></Row>
        <Stack><Card><Text>Stack: under</Text></Card><Row justify="end"><Badge tone="accent">over</Badge></Row></Stack>
      </Section>
    </>
  );
}

function Gallery() {
  const [tab, setTab] = useState(0);
  const [at, setAt] = useState("top");
  return (
    <Window title="UI gallery">
      <Page>
        <Tabs titles={["Controls", "Show", "Pages"]} selected={tab} onChange={setTab}>
          <PageBody page="controls"><Controls /></PageBody>
          <PageBody page="show"><Shows /></PageBody>
          <Pages at={at} page={(key, _shown, end) => key === "top" ? (
            <PageBody page="pages">
              <Link label="A sub-page" value="Link" focusKey="link" onPress={() => setAt("sub")} />
              {end}
            </PageBody>
          ) : (
            <PageBody page="sub">
              <SubPage back="Back" title="A sub-page" onBack={() => setAt("top")}>
                <Note>Back, or B, goes back.</Note>
              </SubPage>
              {end}
            </PageBody>
          )} />
        </Tabs>
        <Divider />
        <HelpLine placeholder="The help of the control you are at shows here." />
      </Page>
    </Window>
  );
}

mount(<Gallery />, { open: true });
