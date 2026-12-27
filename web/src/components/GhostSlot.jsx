import { ghost } from '../lib/prefs'
import { lazy } from './shell'

// Own chunk (start page budget). If it cannot be loaded, the overview works without him.
const Card = lazy(() => import('./Ghost').then(m => m.GhostCard, () => () => null))
export const GhostSlot = () => ghost.value ? <Card /> : null
