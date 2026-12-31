export const STATES = {
  plays: {text: 'Plays', bars: 4, about: 'Played in our tests, or confirmed by a user.'},
  works: {text: 'Works', bars: 4, about: 'Used in our tests.'},
  trouble: {text: 'Plays with problems', bars: 3, about: 'Can be played, with a known fault.'},
  starts: {text: 'Starts', bars: 2, about: 'Reaches its menu. Not played further yet.'},
  confirm: {text: 'Fix to confirm', bars: 1, about: 'A reported fault is fixed. Nobody has confirmed it with the real game yet.'},
  no: {text: 'Not yet', bars: 0, about: 'Does not run, and the cause is not known yet.'},
};

export const Level = ({state}) => <span className="level" aria-hidden="true">{[0, 1, 2, 3].map(n => <i key={n} className={n < STATES[state].bars ? 'on' : undefined} />)}</span>;
export const State = ({state}) => <span className={'state ' + state}><Level state={state} />{STATES[state].text}</span>;
